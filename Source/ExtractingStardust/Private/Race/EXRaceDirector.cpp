#include "Race/EXRaceDirector.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Flight/EXHoverCraft.h"
#include "Game/EXProfile.h"
#include "Race/EXBoostArrows.h"
#include "Race/EXTrackSigns.h"
#include "Race/EXCheckpointGate.h"
#include "UnrealClient.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformMisc.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/CommandLine.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/Parse.h"

namespace
{
	constexpr float RaceCmPerM = 100.0f;
	constexpr int32 GridRows = 3;
	constexpr int32 GridColumns = 6;
	constexpr float GridFrontM = 90.0f;     // the front row stands this far along the race line from A
	constexpr float CheckpointEveryM = 2500.0f;  // checkpoints along the line, as in the Unity version
	constexpr int32 CheckpointPrize = 40;         // STARDUST per checkpoint, paid on extraction
	constexpr int32 AllCheckpointsPrize = 300;    // and this on top for all of them
	constexpr float RowGapM = 14.0f;
	constexpr float ColumnGapM = 8.0f;      // 6 abreast in 48 m: the road at the start is 60 m wide
	constexpr float FinishMarginM = 25.0f;  // the finish line: this far before the end of the race line (B)
	constexpr float BotsAfterPlayerS = 15.0f;  // Bots mode: the race ends this long after the player is done (Enter ends it at once)
	constexpr float FinishRadiusM = 45.0f;      // reaching the last point of the line also counts as the finish
	constexpr float TestTimeLimitS = 1500.0f;
	constexpr int32 MenuItems = 5;          // 0 solo, 1 bots, 2 map, 3 hangar, 4 quit
	/** The maps the menu races on (player, 2026-11-02): the desert and the Selva Esmeralda. */
	const TCHAR* const MapPaths[] = { TEXT("/Game/Maps/Expedition"), TEXT("/Game/Maps/Selva") };
	const TCHAR* const MapTitles[] = { TEXT("RED DUST DIVIDE"), TEXT("SELVA ESMERALDA") };
	constexpr int32 MapCount = 2;
	/** Bot pace against the ideal line, by bot (the tuning knob for how good the bots are). */
	// Player, 2026-10-30 ("os bots têm de ser mais difíceis"): 100 % down to 90 % of the ideal pace (was 95 to 82).
	constexpr float BotSkills[] = { 1.0f, 0.99f, 0.98f, 0.97f, 0.96f, 0.96f, 0.95f, 0.94f, 0.94f, 0.93f, 0.92f, 0.92f, 0.91f, 0.90f, 0.90f };

	FString DirectorClock(float Seconds)
	{
		const int32 Minutes = FMath::FloorToInt(Seconds / 60.0f);
		return FString::Printf(TEXT("%d:%05.2f"), Minutes, Seconds - Minutes * 60.0f);
	}
}

AEXRaceDirector::AEXRaceDirector()
{
	PrimaryActorTick.bCanEverTick = true;
	bTest = FParse::Param(FCommandLine::Get(), TEXT("EXRaceTest"));
	bInspect = FParse::Param(FCommandLine::Get(), TEXT("EXInspect"));
	bTest |= bInspect;   // the inspector is a test run: the player's ship drives itself and the game quits at the end
	bCrashTest = (!bTest || FParse::Param(FCommandLine::Get(), TEXT("EXCrashTest"))) && !FParse::Param(FCommandLine::Get(), TEXT("EXNoCrashTest"));
	TestLimitS = TestTimeLimitS;
	FParse::Value(FCommandLine::Get(), TEXT("EXRaceSeconds="), TestLimitS);
}

void AEXRaceDirector::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (bMenu || Mode == EEXRaceMode::Hangar)
	{
		// The menu stands in the workshop: the chosen ship on the turntable, the lights down (the ship can be changed
		// from the menu too). The hangar switches the lights on.
		if (AEXHoverCraft* Player = Cast<AEXHoverCraft>(UGameplayStatics::GetPlayerPawn(this, 0)))
		{
			Player->SetRaceHold(true);
			if (bMenu)
			{
				Player->EnterShowroom();
			}
			else if (!Player->IsInHangar())
			{
				Player->EnterHangar();
			}
		}
		return;
	}
	if (!bReady)
	{
		Setup();
		return;
	}
	if (!bStarted)
	{
		Countdown -= DeltaSeconds;
		const int32 Beep = FMath::CeilToInt(Countdown);   // the lights: 3, 2, 1, then the start
		if (Beep != LastCountdownBeep && Beep >= 1 && Beep <= 3)
		{
			LastCountdownBeep = Beep;
			if (AEXHoverCraft* Me = PlayerCraft())
			{
				Me->PlayChime(10);
			}
		}
		if (Countdown <= 0.0f)
		{
			bStarted = true;
			if (AEXHoverCraft* Me = PlayerCraft())
			{
				Me->PlayChime(11);
			}
			Countdown = 0.0f;
			for (FEXRacer& Racer : Racers)
			{
				if (IsValid(Racer.Craft))
				{
					Racer.Craft->SetRaceHold(false);
					Racer.Craft->LockShip();
				}
			}
			Post(TEXT("PARTIDA!"));
		}
		UpdateStandings();
		return;
	}
	if (bOver)
	{
		OverTime += DeltaSeconds;
		if (bTest && OverTime > 5.0f)
		{
			FPlatformMisc::RequestExit(false);
		}
		return;
	}

	RaceTime += DeltaSeconds;
	if (bCrashTest && Mode == EEXRaceMode::Bots)
	{
		CrashTest();
	}
	for (FEXRacer& Racer : Racers)
	{
		AEXHoverCraft* Craft = Racer.Craft;
		if (!IsValid(Craft) || Racer.bFinished || Racer.bOut)
		{
			continue;
		}
		if (Craft->IsEliminated())
		{
			Racer.bOut = true;
			Racer.OutAtM = Craft->GetRaceProgressM();
			DropToPool(Racer);
		}
		else if ((Craft->GetRaceProgressM() >= RouteLengthM - FinishMarginM
			|| (Route.Num() > 0 && FVector2D::Distance(FVector2D(Craft->GetActorLocation().X, Craft->GetActorLocation().Y) / 100.0, FVector2D(Route.Last())) < FinishRadiusM)) && !GatesMissing(Racer))
		{
			Racer.bFinished = true;
			Racer.FinishTime = RaceTime;
			Racer.Checkpoint = CheckpointCount;   // B is the last checkpoint
			if (Racer.bPlayer)
			{
				PlayerCheckpoint = CheckpointCount;
				LastCheckpointTime = RaceTime;
			}
			Craft->SetRaceHold(true);
			Post(FString::Printf(TEXT("%s chegou a B em %s"), *Racer.Name, *DirectorClock(RaceTime)));
		}
		// Checkpoints: the player has to fly through every gate, in order (player, 2026-10-27: "obrigatórios para evitar
		// batotas"); the bots count by the distance along the race (as in the Unity version).
		int32 Reached = FMath::Clamp(FMath::FloorToInt(Craft->GetRaceProgressM() / FMath::Max(1.0f, RouteLengthM) * CheckpointCount), 0, CheckpointCount);
		if (Racer.bPlayer && Gates.Num() > 0 && !Racer.bFinished)
		{
			Reached = PlayerGates(Craft, Racer.Checkpoint);
		}
		if (!Racer.bOut && Reached > Racer.Checkpoint)
		{
			Racer.Checkpoint = Reached;
			if (Racer.bPlayer)
			{
				PlayerCheckpoint = Reached;
				LastCheckpointTime = RaceTime;
				if (Reached < CheckpointCount)
				{
					Post(FString::Printf(TEXT("CHECKPOINT %d / %d  ·  %s  ·  +%d STARDUST"), Reached, CheckpointCount, *DirectorClock(RaceTime), CheckpointPrize));
					Craft->PlayChime(12);
				}
			}
		}
		if (Racer.bPlayer && (Racer.bOut || Racer.bFinished))
		{
			PlayerDoneTime = RaceTime;
			for (TObjectPtr<AEXCheckpointGate>& Gate : GateActors)
			{
				if (IsValid(Gate))
				{
					Gate->SetState(0);
				}
			}
			if (IsValid(FinishGate) && !bFinishGateDone)
			{
				FinishGate->SetState(Racer.bFinished ? 2 : 0);   // a green flash on extraction, once
				bFinishGateDone = true;
			}
		}
	}
	UpdateStandings();
	// The pack stays with the player: a bot behind gains up to 15 % (1.6 km back), one far ahead gives back up to 6 %.
	if (const AEXHoverCraft* Me = PlayerCraft())
	{
		const float Mine = Me->GetRaceProgressM();
		for (FEXRacer& Racer : Racers)
		{
			if (Racer.bPlayer || !IsValid(Racer.Craft) || Racer.bOut || Racer.bFinished)
			{
				continue;
			}
			const float Behind = Mine - Racer.Craft->GetRaceProgressM();
			const float CatchUp = Behind > 0.0f ? 1.0f + 0.15f * FMath::Clamp((Behind - 100.0f) / 1500.0f, 0.0f, 1.0f)
				: 1.0f - 0.06f * FMath::Clamp((-Behind - 300.0f) / 1500.0f, 0.0f, 1.0f);
			Racer.Craft->SetBotCatchUp(IsPlayerDone() ? 1.0f : CatchUp);
		}
	}
	if (RaceTime > 3.0f)
	{
		FpsTime += DeltaSeconds;
		++FpsFrames;
		WorstDt = FMath::Max(WorstDt, DeltaSeconds);
		if (DeltaSeconds > 0.06f && FpsFrames < 100000)
		{
			UE_LOG(LogTemp, Display, TEXT("EXRACE hitch %.0f ms at %.1f s"), DeltaSeconds * 1000.0f, RaceTime);
		}
	}
	if (bInspect)
	{
		Inspect(DeltaSeconds);
	}
	// The automated test shows where the frame time goes (2026-12-13: CPU game/render and each GPU pass) on its
	// photos, so a slow map can be read from them.
	if (bTest && !bInspect && !bStatsShown)
	{
		bStatsShown = true;
		GEngine->Exec(GetWorld(), TEXT("stat unit"));
		GEngine->Exec(GetWorld(), TEXT("stat gpu"));
	}
	// The automated test photographs the race with its HUD every 15 s (Saved/RaceTest).
	if (bTest && !bInspect && RaceTime >= NextShotTime && !FParse::Param(FCommandLine::Get(), TEXT("EXNoShots")))
	{
		NextShotTime += 15.0f;
		FScreenshotRequest::RequestScreenshot(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("RaceTest"), FString::Printf(TEXT("race_%03d.png"),
			FMath::RoundToInt(RaceTime))), true, false);
	}

	bool bAllDone = true;
	for (const FEXRacer& Racer : Racers)
	{
		bAllDone &= Racer.bFinished || Racer.bOut;
	}
	const bool bPlayerDone = PlayerDoneTime >= 0.0f;
	// Solo: over when the player is done. Bots: when everyone is done, or a minute after the player.
	if (bAllDone || (bPlayerDone && (Mode == EEXRaceMode::Solo || RaceTime - PlayerDoneTime > BotsAfterPlayerS))
		|| (bTest && RaceTime > TestLimitS))
	{
		Finish();
	}
}

bool AEXRaceDirector::TogglePause()
{
	if (bMenu || !bReady || bOver || Mode == EEXRaceMode::Hangar || IsPlayerDone())
	{
		return false;
	}
	bPaused = !bPaused;
	PauseChoice = 0;
	UGameplayStatics::SetGamePaused(this, bPaused);
	return true;
}

void AEXRaceDirector::MenuInput(int32 Step)
{
	if (bPaused)
	{
		if (Step != 0)
		{
			PauseChoice = (PauseChoice + Step + 3) % 3;
			return;
		}
		if (PauseChoice == 0)
		{
			TogglePause();
		}
		else if (PauseChoice == 1)
		{
			bPaused = false;
			UGameplayStatics::SetGamePaused(this, false);
			ReturnToMenu();
		}
		else if (APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0))
		{
			PlayerController->ConsoleCommand(TEXT("quit"));
		}
		return;
	}
	if (!bMenu)
	{
		// On the results: Enter / X goes back to the menu. Past the line, before the results: it shows them at once.
		if (bOver && Step == 0 && OverTime > 1.5f)
		{
			ReturnToMenu();
		}
		else if (!bOver && Step == 0 && PlayerDoneTime >= 0.0f && RaceTime - PlayerDoneTime > 1.0f)
		{
			Finish();
		}
		return;
	}
	if (Step != 0)
	{
		MenuChoice = (MenuChoice + Step + MenuItems) % MenuItems;
		return;
	}
	if (MenuChoice == 2)
	{
		// The map line: Enter changes the map the expedition races on (the level opens when the race starts).
		MapChoice = (MapChoice + 1) % MapCount;
		return;
	}
	if ((MenuChoice == 0 || MenuChoice == 1) && TravelToChosenMap(MenuChoice == 0 ? EEXRaceMode::Solo : EEXRaceMode::Bots))
	{
		return;
	}
	if (MenuChoice == 4)
	{
		if (APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0))
		{
			PlayerController->ConsoleCommand(TEXT("quit"));
		}
		return;
	}
	bMenu = false;
	AEXHoverCraft* Player = Cast<AEXHoverCraft>(UGameplayStatics::GetPlayerPawn(this, 0));
	if (MenuChoice == 3)
	{
		Mode = EEXRaceMode::Hangar;
		if (Player)
		{
			Player->EnterHangar();
		}
		return;
	}
	if (Player)
	{
		Player->ExitShowroom();   // back to the start, before Setup puts it on the grid
	}
	Mode = MenuChoice == 0 ? EEXRaceMode::Solo : EEXRaceMode::Bots;
	LastRaceMode = Mode;
	if (Mode == EEXRaceMode::Bots)
	{
		BotCount = 15;
	}
}

void AEXRaceDirector::LaunchExpedition()
{
	if (TravelToChosenMap(LastRaceMode == EEXRaceMode::Solo ? EEXRaceMode::Solo : EEXRaceMode::Bots))
	{
		return;
	}
	if (AEXHoverCraft* Player = Cast<AEXHoverCraft>(UGameplayStatics::GetPlayerPawn(this, 0)))
	{
		Player->ExitShowroom();
	}
	bMenu = false;
	Mode = LastRaceMode;
	if (Mode == EEXRaceMode::Bots)
	{
		BotCount = 15;
	}
}

void AEXRaceDirector::OpenMenu()
{
	bMenu = true;
	// The map line starts on the map that is loaded.
	MapChoice = UGameplayStatics::GetCurrentLevelName(this, true).Equals(TEXT("Selva"), ESearchCase::IgnoreCase) ? 1 : 0;
}

FString AEXRaceDirector::GetMapTitle() const
{
	return MapTitles[FMath::Clamp(MapChoice, 0, MapCount - 1)];
}

bool AEXRaceDirector::IsChosenMapLoaded() const
{
	return UGameplayStatics::GetCurrentLevelName(this, true).Equals(FPaths::GetBaseFilename(MapPaths[FMath::Clamp(MapChoice, 0, MapCount - 1)]),
		ESearchCase::IgnoreCase);
}

bool AEXRaceDirector::TravelToChosenMap(EEXRaceMode RaceMode)
{
	if (IsChosenMapLoaded())
	{
		return false;
	}
	// ?Mode=Solo / ?Mode=Bots on the URL: the other map starts straight on the race (EXGameMode).
	UGameplayStatics::OpenLevel(this, FName(MapPaths[FMath::Clamp(MapChoice, 0, MapCount - 1)]), true,
		RaceMode == EEXRaceMode::Solo ? TEXT("Mode=Solo") : TEXT("Mode=Bots"));
	return true;
}

void AEXRaceDirector::ReturnToMenu()
{
	UGameplayStatics::OpenLevel(this, FName(*UGameplayStatics::GetCurrentLevelName(this, true)));
}

void AEXRaceDirector::HoverMenuChoice(int32 Choice)
{
	if (bMenu)
	{
		MenuChoice = FMath::Clamp(Choice, 0, MenuItems - 1);
	}
}

void AEXRaceDirector::StartMenuChoice(int32 Choice)
{
	if (!bMenu)
	{
		return;
	}
	MenuChoice = FMath::Clamp(Choice, 0, MenuItems - 1);
	MenuInput(0);
}

void AEXRaceDirector::Setup()
{
	// The player's craft and its race line exist from its BeginPlay on; until then, wait.
	AEXHoverCraft* Player = Cast<AEXHoverCraft>(UGameplayStatics::GetPlayerPawn(this, 0));
	if (!Player || Player->GetMapRoute().Num() < 100)
	{
		return;
	}
	Route = Player->GetMapRoute();
	RouteLengthM = (Route.Num() - 1) * 5.0f;
	CheckpointCount = FMath::Clamp(FMath::RoundToInt(RouteLengthM / CheckpointEveryM), 4, 40);
	PlaceGates(Player);
	Pool = 0;
	PoolItems.Reset();
	LastPoolGain = 0;
	LastPoolTime = -100.0f;
	PlayerCheckpoint = 0;
	LastCheckpointTime = -100.0f;
	Summary = FEXRaceSummary();

	// Solo: the front row, in the middle. Bots: the back row (the player has to fight through).
	const int32 PlayerSlot = Mode == EEXRaceMode::Bots ? (GridRows - 1) * GridColumns + 2 : 2;
	LootRandom.Initialize(static_cast<int32>(FDateTime::Now().GetTicks() & 0x7fffffff));
	// What the hangar fitted (Docs/MODULOS.md): the modules and the four quick slots, at risk until B. The consumables
	// carried leave the safe stock; the ones not used come back on extraction.
	Player->SetRaceRules();
	TArray<FEXItem> MyModules;
	int32 MyInsured = 0;
	if (UEXProfileSave* Profile = Player->EnsureProfile())
	{
		const FString Ship = Player->GetShipName();
		MyModules = Profile->EquippedCopy(Ship);
		const FEXBuild* Build = Profile->FindBuild(Ship);
		MyInsured = Build ? Build->Insured : 0;
		EXEconomy::SanitizeQuick(Profile);
		Player->SetQuickSlots(Profile->Quick);
		for (const FEXQuickSlot& Quick : Profile->Quick)
		{
			if (!bTest)   // the automated test never spends the pilot's stock
			{
				Profile->AddStock(static_cast<EEXConsumable>(Quick.Kind), -Quick.Count);
			}
		}
	}
	Player->SetModules(MyModules);
	if (bTest)
	{
		Player->SetBot(Player->GetShipIndex(), 0.95f, 0.0f);
	}
	Player->SetRaceHold(true);
	PlaceOnGrid(Player, PlayerSlot);
	FEXRacer& Me = Racers.AddDefaulted_GetRef();
	Me.Craft = Player;
	Me.Name = TEXT("TU");
	Me.bPlayer = true;
	Me.Modules = MyModules;
	Me.Insured = MyInsured;

	if (Mode == EEXRaceMode::Bots)
	{
		int32 Slot = 0;
		for (int32 Bot = 0; Bot < BotCount && Slot < GridRows * GridColumns; ++Bot, ++Slot)
		{
			if (Slot == PlayerSlot)
			{
				++Slot;
			}
			FActorSpawnParameters Params;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			AEXHoverCraft* Craft = GetWorld()->SpawnActor<AEXHoverCraft>(AEXHoverCraft::StaticClass(),
				Player->GetActorLocation() + FVector(0.0f, 0.0f, 1000.0f * (Bot + 1)), FRotator::ZeroRotator, Params);
			if (!Craft)
			{
				continue;
			}
			// BeginPlay has run inside SpawnActor: the bot has the race line already. Player, 2026-10-21: "not dumb, but
			// not too clever" - no bot drives the ideal line flat out: three tiers (5, 6 and 4 bots) from 95 % down to
			// 82 % of the ideal pace; the weaker wander more in their lane and misjudge more bends. Each keeps roughly
			// to its grid column (lanes 4 m apart round the line).
			const float Skill = BotSkills[Bot % static_cast<int32>(UE_ARRAY_COUNT(BotSkills))];
			const float Lane = ((Slot % GridColumns) - (GridColumns - 1) * 0.5f) * ColumnGapM;   // its grid column
			Craft->SetRaceRules();
			Craft->SetBot(Bot % 5, Skill, Lane);
			// Real pieces (doc 03): what a destroyed bot loses is real loot for the extractors. Better bots, better gear.
			TArray<FEXItem> BotModules;
			EXMeta::RollBotBuild(Craft->GetShipName(), Skill >= 0.92f ? 2 : (Skill >= 0.87f ? 1 : 0), LootRandom, BotSerial, BotModules);
			Craft->SetModules(BotModules);
			const int32 Tier = Skill >= 0.92f ? 2 : (Skill >= 0.87f ? 1 : 0);
			TArray<FEXItem> BotCargo;
			EXMeta::RollBotCargo(Tier, LootRandom, BotSerial, 2 + Tier + LootRandom.RandRange(0, 2), BotCargo);
			Craft->SetRaceHold(true);
			PlaceOnGrid(Craft, Slot);
			FEXRacer& Racer = Racers.AddDefaulted_GetRef();
			Racer.Craft = Craft;
			Racer.Name = FString::Printf(TEXT("%s #%d"), *Craft->GetShipName(), Bot + 2);
			Racer.Modules = BotModules;
			Racer.Cargo = BotCargo;
		}
	}
	bReady = true;
	Countdown = 4.0f;
	UpdateStandings();
	UE_LOG(LogTemp, Display, TEXT("EXRACE READY mode=%s racers=%d route=%.1f km"), Mode == EEXRaceMode::Bots ? TEXT("Bots") : TEXT("Solo"),
		Racers.Num(), RouteLengthM / 1000.0f);
}

void AEXRaceDirector::PlaceOnGrid(AEXHoverCraft* Craft, int32 Slot)
{
	// Player, 2026-10-26: the grid in straight rows, every craft facing the same way. The rows stand behind the front
	// row along the direction of the line there (not along its curve), the columns square to it.
	const int32 Row = Slot / GridColumns;
	const int32 Column = Slot % GridColumns;
	const int32 I = FMath::Clamp(FMath::RoundToInt(GridFrontM / 5.0f), 4, Route.Num() - 5);
	const FVector2D Dir = (Route[I + 4] - Route[I - 4]).GetSafeNormal();
	const FVector2D Spot = Route[I] - Dir * (Row * RowGapM) + FVector2D(-Dir.Y, Dir.X) * ((Column - (GridColumns - 1) * 0.5f) * ColumnGapM);
	FVector Location(Spot.X * RaceCmPerM, Spot.Y * RaceCmPerM, Craft->GetActorLocation().Z);
	// The ground under the slot (the craft ignore the Visibility channel once the race rules are on).
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(EXRaceGrid), true);
	if (GetWorld()->LineTraceSingleByChannel(Hit, FVector(Location.X, Location.Y, 200000.0f), FVector(Location.X, Location.Y, -100000.0f),
		ECC_Visibility, Params))
	{
		Location.Z = Hit.ImpactPoint.Z + 250.0f;
	}
	Craft->PlaceAt(Location, FMath::RadiansToDegrees(FMath::Atan2(Dir.Y, Dir.X)));
}

void AEXRaceDirector::Post(const FString& Message)
{
	Feed.Add(TPair<float, FString>(RaceTime, Message));
	if (Feed.Num() > 8)
	{
		Feed.RemoveAt(0);
	}
	UE_LOG(LogTemp, Display, TEXT("EXRACE t=%s %s"), *DirectorClock(RaceTime), *Message);
}

void AEXRaceDirector::UpdateStandings()
{
	// Finished first (by time), then the ones still racing (by distance), then the ones left on the way (by distance).
	Standings = Racers;
	Standings.Sort([](const FEXRacer& A, const FEXRacer& B)
	{
		const int32 RankA = A.bFinished ? 0 : (A.bOut ? 2 : 1);
		const int32 RankB = B.bFinished ? 0 : (B.bOut ? 2 : 1);
		if (RankA != RankB)
		{
			return RankA < RankB;
		}
		if (RankA == 0)
		{
			return A.FinishTime < B.FinishTime;
		}
		if (RankA == 2)
		{
			return A.OutAtM > B.OutAtM;
		}
		const float ProgressA = IsValid(A.Craft) ? A.Craft->GetRaceProgressM() : 0.0f;
		const float ProgressB = IsValid(B.Craft) ? B.Craft->GetRaceProgressM() : 0.0f;
		return ProgressA > ProgressB;
	});
	PlayerPlace = 1 + FMath::Max(0, Standings.IndexOfByPredicate([](const FEXRacer& Racer) { return Racer.bPlayer; }));
}

int32 AEXRaceDirector::GetCheckpointPrize()
{
	return CheckpointPrize;
}

void AEXRaceDirector::Finish()
{
	bOver = true;
	if (bInspect)
	{
		WriteInspectReport();
	}
	// The bots still racing get a finishing time from their pace so far (as in the Unity version): a full classification.
	for (FEXRacer& Racer : Racers)
	{
		if (Racer.bPlayer || Racer.bFinished || Racer.bOut || !IsValid(Racer.Craft))
		{
			continue;
		}
		const float Progress = Racer.Craft->GetRaceProgressM();
		const float Pace = FMath::Max(60.0f, Progress / FMath::Max(1.0f, RaceTime));
		Racer.FinishTime = RaceTime + FMath::Max(0.0f, RouteLengthM - Progress) / Pace;
		Racer.bFinished = true;
		Racer.bProjected = true;
		Racer.Checkpoint = CheckpointCount;
	}
	for (FEXRacer& Racer : Racers)
	{
		if (IsValid(Racer.Craft))
		{
			Racer.Craft->SetRaceHold(true);
		}
	}
	UpdateStandings();
	SettleExtraction();
	UpdateStandings();
	Summary.Place = PlayerPlace;
	if (FpsFrames > 0)
	{
		UE_LOG(LogTemp, Display, TEXT("EXRACE FPS average %.1f worst %.1f over %.0f s"), FpsFrames / FMath::Max(0.01f, FpsTime),
			1.0f / FMath::Max(0.001f, WorstDt), FpsTime);
	}
	Post(FString::Printf(TEXT("FIM DA EXPEDI\u00C7\u00C3O  \u00B7  esp\u00F3lio %d STARDUST"), Pool));
	for (int32 Place = 0; Place < Standings.Num(); ++Place)
	{
		const FEXRacer& Racer = Standings[Place];
		const FString Result = Racer.bFinished ? DirectorClock(Racer.FinishTime)
			: (Racer.bOut ? FString::Printf(TEXT("ficou no km %.1f"), Racer.OutAtM / 1000.0f)
				: FString::Printf(TEXT("ainda no km %.1f"), IsValid(Racer.Craft) ? Racer.Craft->GetRaceProgressM() / 1000.0f : 0.0f));
		static const TCHAR* States[4] = { TEXT("-"), TEXT("EXTRACTED"), TEXT("DESTROYED"), TEXT("STRANDED") };
		UE_LOG(LogTemp, Display, TEXT("EXRACE RESULT %2d %s %s %s +%d"), Place + 1, *Racer.Name, *Result, States[FMath::Min<int32>(Racer.State, 3)],
			Racer.Reward);
	}
}

int32 AEXRaceDirector::GetRivalsTotal() const
{
	return FMath::Max(0, Racers.Num() - 1);
}

int32 AEXRaceDirector::GetRivalsLeft() const
{
	int32 Left = 0;
	for (const FEXRacer& Racer : Racers)
	{
		Left += !Racer.bPlayer && !Racer.bOut ? 1 : 0;
	}
	return Left;
}

int32 AEXRaceDirector::GetCargoInPlay() const
{
	int32 Value = 0;
	for (const FEXRacer& Racer : Racers)
	{
		if (!Racer.bPlayer && !Racer.bOut)
		{
			for (const FEXItem& Item : Racer.Cargo)
			{
				Value += Item.Value;
			}
		}
	}
	return Value;
}

void AEXRaceDirector::DropToPool(FEXRacer& Racer)
{
	// Destroyed: all its modules but the insured one and all its cargo fall into the piggy bank.
	if (Racer.bDropped)
	{
		return;
	}
	Racer.bDropped = true;
	Racer.Dropped.Reset();
	for (const int32 Lost : EXMeta::SelectLosses(Racer.Modules, Racer.Insured, LootRandom))
	{
		Racer.Dropped.Add(Racer.Modules[Lost]);
	}
	Racer.Dropped.Append(Racer.Cargo);
	Racer.Cargo.Reset();
	int32 Value = 0;
	for (const FEXItem& Item : Racer.Dropped)
	{
		Value += Item.Value;
	}
	Racer.LostValue = Value;
	PoolItems.Append(Racer.Dropped);
	Pool += Value;
	if (!Racer.bPlayer && Value > 0)
	{
		if (AEXHoverCraft* Me = PlayerCraft())
		{
			Me->PlayChime(13);   // coins falling into the piggy bank
		}
	}
	LastPoolGain = Value;
	LastPoolTime = RaceTime;
	Post(Value > 0 ? FString::Printf(TEXT("%s DESTRU\u00CDDO  \u00B7  +%s no porquinho (%d pe\u00E7as)"), *Racer.Name, *FString::FromInt(Value), Racer.Dropped.Num())
		: FString::Printf(TEXT("%s DESTRU\u00CDDO (km %.1f)"), *Racer.Name, Racer.OutAtM / 1000.0f));
}

void AEXRaceDirector::CrashTest()
{
	// For testing (player, 2026-11-02: "quero que uma, duas, três naves se acidentem na minha frente para ver o efeito da
	// explosão logo no início da corrida"): three bots just ahead of the player blow up in the first seconds, each a
	// different way (shoved from behind, hit from the side, nose first; AEXHoverCraft::EXBoom), so the wreck, the fire
	// and the explosion are seen close up at speed. -EXNoCrashTest switches it off; remove it when the test is done.
	if (CrashTestDone >= 3 || RaceTime < NextCrashTestTime)
	{
		return;
	}
	const AEXHoverCraft* Me = PlayerCraft();
	if (!Me || Me->IsEliminated())
	{
		return;
	}
	// the nearest bot 30-160 m ahead of the player along the race line, still racing and already fast
	AEXHoverCraft* Pick = nullptr;
	float Nearest = TNumericLimits<float>::Max();
	for (const FEXRacer& Racer : Racers)
	{
		AEXHoverCraft* Craft = Racer.Craft;
		if (Racer.bPlayer || Racer.bOut || Racer.bFinished || !IsValid(Craft) || Craft->IsEliminated())
		{
			continue;
		}
		const float Ahead = Craft->GetRaceProgressM() - Me->GetRaceProgressM();
		// 20-300 m ahead and over 120 km/h (was 30-160 m and 200 km/h: a player behind or ahead of the pack never saw one)
		if (Ahead > 20.0f && Ahead < 300.0f && Craft->GetSpeedKmh() > 120.0f && Ahead < Nearest)
		{
			Nearest = Ahead;
			Pick = Craft;
		}
	}
	if (!Pick)
	{
		NextCrashTestTime = RaceTime + 0.5f;   // nobody in reach yet: look again in half a second
		return;
	}
	static const int32 Causes[3] = { 4, 2, 3 };
	UE_LOG(LogTemp, Display, TEXT("EXRACE CRASHTEST %d/3 %s %.0f m ahead"), CrashTestDone + 1, *Pick->GetShipName(), Nearest);
	Pick->EXBoom(Causes[CrashTestDone]);
	if (bTest)
	{
		NextShotTime = FMath::Min(NextShotTime, RaceTime + 0.7f);   // the automated test photographs each one
	}
	++CrashTestDone;
	NextCrashTestTime = RaceTime + 3.5f;
}

AEXHoverCraft* AEXRaceDirector::PlayerCraft() const
{
	for (const FEXRacer& Racer : Racers)
	{
		if (Racer.bPlayer && IsValid(Racer.Craft))
		{
			return Racer.Craft;
		}
	}
	return nullptr;
}

void AEXRaceDirector::PlaceGates(const AEXHoverCraft* Player)
{
	for (TObjectPtr<AEXCheckpointGate>& Gate : GateActors)
	{
		if (IsValid(Gate))
		{
			Gate->Destroy();
		}
	}
	GateActors.Reset();
	if (IsValid(FinishGate))
	{
		FinishGate->Destroy();
	}
	FinishGate = nullptr;
	bFinishGateDone = false;
	Gates.Reset();
	MissedGate = 0;
	LastGateShot = -1;
	const int32 N = Route.Num();
	const TArray<float>& HalfWidths = Player->GetMapRouteHalfWidth();
	const TArray<float>& Heights = Player->GetMapRouteZ();
	UWorld* World = GetWorld();
	if (!World || N < 200 || Heights.Num() != N || Mode == EEXRaceMode::Hangar || FParse::Param(FCommandLine::Get(), TEXT("EXNoGates")))
	{
		return;
	}
	FCollisionQueryParams Query(SCENE_QUERY_STAT(EXGate), true);
	auto Turn = [this, N](int32 I)
	{
		const FVector2D In = (Route[I] - Route[FMath::Max(I - 12, 0)]).GetSafeNormal();
		const FVector2D Out = (Route[FMath::Min(I + 12, N - 1)] - Route[I]).GetSafeNormal();
		return static_cast<float>(FMath::Abs(In ^ Out));
	};
	auto Line = [this, &Heights](int32 I)
	{
		return FVector(Route[I].X * RaceCmPerM, Route[I].Y * RaceCmPerM, Heights[I] * RaceCmPerM);
	};
	auto UnderRoof = [&](int32 I)
	{
		FHitResult Hit;
		return World->LineTraceSingleByChannel(Hit, Line(I) + FVector(0.0f, 0.0f, 300.0f), Line(I) + FVector(0.0f, 0.0f, 8000.0f), ECC_WorldStatic, Query);
	};
	// A pylon's foot: out from the line to the road's edge, stopping short of a wall or a bank, then down to the floor from
	// just above the line (from 60 m up it found the tops of overhangs and arches: a gate stood up there out of sight,
	// player 2026-11-01).
	auto Edge = [&](int32 I, float HalfW, float Sign)
	{
		const FVector2D Dir = (Route[FMath::Min(I + 2, N - 1)] - Route[FMath::Max(I - 2, 0)]).GetSafeNormal();
		const FVector Out(-Dir.Y * Sign, Dir.X * Sign, 0.0f);
		const FVector From = Line(I) + FVector(0.0f, 0.0f, 300.0f);
		float Reach = (HalfW + 4.0f) * RaceCmPerM;
		FHitResult Hit;
		if (World->LineTraceSingleByChannel(Hit, From, From + Out * Reach, ECC_WorldStatic, Query))
		{
			Reach = FMath::Max(Hit.Distance - 250.0f, 800.0f);
		}
		const FVector At = Line(I) + Out * Reach;
		return World->LineTraceSingleByChannel(Hit, At + FVector(0.0f, 0.0f, 1500.0f), At - FVector(0.0f, 0.0f, 6000.0f), ECC_WorldStatic, Query)
			? FVector(Hit.ImpactPoint) : At;
	};
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	for (int32 K = 1; K < CheckpointCount; ++K)
	{
		// Odd checkpoints at the apex of the tightest bend near their place, even ones on the straightest bit (the
		// straight joining two bends), within 300 m either way; never under a cave's roof.
		const int32 Target = FMath::Clamp(FMath::RoundToInt(static_cast<float>(K) * (N - 1) / CheckpointCount), 70, N - 71);
		const bool bBend = K % 2 == 1;
		int32 Best = INDEX_NONE;
		float BestScore = -1.0e9f;
		for (int32 I = Target - 60; I <= Target + 60; I += 3)
		{
			const float Score = bBend ? Turn(I) : -Turn(I);
			if (Score > BestScore && !UnderRoof(I))
			{
				BestScore = Score;
				Best = I;
			}
		}
		Best = Best == INDEX_NONE ? Target : Best;
		FEXGate& Gate = Gates.AddDefaulted_GetRef();
		Gate.Centre = Route[Best];
		Gate.AlongM = Best * 5.0f;
		const float HalfW = HalfWidths.IsValidIndex(Best) ? HalfWidths[Best] : 0.0f;
		Gate.HalfW = HalfW >= 4.0f ? FMath::Clamp(HalfW, 8.0f, 60.0f) : 30.0f;
		const FVector L = Edge(Best, Gate.HalfW, -1.0f), R = Edge(Best, Gate.HalfW, 1.0f);
		AEXCheckpointGate* Actor = World->SpawnActor<AEXCheckpointGate>(Line(Best), FRotator::ZeroRotator, Params);
		if (Actor)
		{
			Actor->Setup(L, R);
		}
		GateActors.Add(Actor);
		UE_LOG(LogTemp, Display, TEXT("EXRACE gate %d at %.0f m  line z %.1f  feet z %.1f / %.1f  span %.0f m"), K, Gate.AlongM,
			Line(Best).Z / RaceCmPerM, L.Z / RaceCmPerM, R.Z / RaceCmPerM, FVector::Dist(L, R) / RaceCmPerM);
	}
	// B, the last checkpoint, has its own gate too: the extraction gate on the finish line, gold, shown once every gate
	// is passed (before, the last checkpoint had no gate and could not be seen).
	{
		const int32 Fi = FMath::Clamp(N - 1 - FMath::RoundToInt(FinishMarginM / 5.0f), 3, N - 4);
		const float HalfW = HalfWidths.IsValidIndex(Fi) && HalfWidths[Fi] >= 4.0f ? FMath::Clamp(HalfWidths[Fi], 8.0f, 60.0f) : 30.0f;
		FinishGate = World->SpawnActor<AEXCheckpointGate>(Line(Fi), FRotator::ZeroRotator, Params);
		if (FinishGate)
		{
			FinishGate->Setup(Edge(Fi, HalfW, -1.0f), Edge(Fi, HalfW, 1.0f));
			FinishGate->SetFinish();
		}
	}
	RefreshGates(0, -1);
	UE_LOG(LogTemp, Display, TEXT("EXRACE gates %d"), Gates.Num());
	// The jumps get their dash-panel arrows (found from the line's height profile).
	if (IsValid(BoostArrows))
	{
		BoostArrows->Destroy();
	}
	BoostArrows = World->SpawnActor<AEXBoostArrows>(FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (BoostArrows)
	{
		BoostArrows->Build(Route, Heights, HalfWidths);
	}
	// Signs, so the way reads in the open sand: chevron boards in the bends, edge poles where no wall shows the road.
	if (IsValid(TrackSigns))
	{
		TrackSigns->Destroy();
	}
	TrackSigns = World->SpawnActor<AEXTrackSigns>(FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (TrackSigns)
	{
		TrackSigns->Build(Route, Heights, HalfWidths);
	}
}

void AEXRaceDirector::RefreshGates(int32 Passed, int32 JustPassed)
{
	// Only the next gate shows (red while it is missed); the one just passed flashes green and goes by itself.
	for (int32 Index = 0; Index < GateActors.Num(); ++Index)
	{
		if (!IsValid(GateActors[Index]))
		{
			continue;
		}
		if (Index == JustPassed)
		{
			GateActors[Index]->SetState(2);
		}
		else if (Index == Passed)
		{
			GateActors[Index]->SetState(MissedGate == Index + 1 ? 3 : 1);
		}
		else if (Index > Passed)
		{
			GateActors[Index]->SetState(0);
		}
	}
	if (IsValid(FinishGate))
	{
		FinishGate->SetState(Passed >= GateActors.Num() ? 1 : 0);
	}
}

int32 AEXRaceDirector::PlayerGates(AEXHoverCraft* Craft, int32 Passed)
{
	if (Passed >= Gates.Num())
	{
		return Passed;
	}
	const FEXGate& Gate = Gates[Passed];
	const FVector2D Here(Craft->GetActorLocation().X / RaceCmPerM, Craft->GetActorLocation().Y / RaceCmPerM);
	const float Dist = FVector2D::Distance(Here, Gate.Centre);
	if (bTest && LastGateShot < Passed && Dist < 420.0f && Dist > 300.0f && !FParse::Param(FCommandLine::Get(), TEXT("EXNoShots")))
	{
		LastGateShot = Passed;
		FScreenshotRequest::RequestScreenshot(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("RaceTest"), FString::Printf(TEXT("gate_%02d.png"), Passed + 1)),
			true, false);
	}
	if (Dist <= Gate.HalfW + 12.0f)
	{
		MissedGate = 0;
		RefreshGates(Passed + 1, Passed);
		return Passed + 1;
	}
	// Gone 250 m past it on the line without flying through it: missed; the player has to go back through it.
	if (MissedGate == 0 && Craft->GetRouteIndex() * 5.0f > Gate.AlongM + 250.0f)
	{
		MissedGate = Passed + 1;
		RefreshGates(Passed, -1);
		Post(FString::Printf(TEXT("FALHASTE O CHECKPOINT %d  \u00B7  VOLTA ATR\u00C1S"), Passed + 1));
		Craft->PlayChime(10);
	}
	return Passed;
}

bool AEXRaceDirector::GatesMissing(const FEXRacer& Racer)
{
	if (!Racer.bPlayer || Racer.Checkpoint >= Gates.Num())
	{
		return false;
	}
	if (MissedGate == 0)
	{
		MissedGate = Racer.Checkpoint + 1;
		RefreshGates(Racer.Checkpoint, -1);
	}
	if (RaceTime - GateNagTime > 4.0f)
	{
		GateNagTime = RaceTime;
		Post(FString::Printf(TEXT("FALTA O CHECKPOINT %d  \u00B7  VOLTA ATR\u00C1S PARA EXTRA\u00CDR"), Racer.Checkpoint + 1));
	}
	return true;
}

void AEXRaceDirector::SettleExtraction()
{
	// EXTRACTED: reached B alive. DESTROYED: dropped all but the insured module and its cargo into the piggy bank (never the
	// insured module). STRANDED: still on the way (keeps everything, wins nothing).
	PlayerNews.Reset();
	TArray<int32> Extracted;
	for (int32 Index = 0; Index < Racers.Num(); ++Index)
	{
		FEXRacer& Racer = Racers[Index];
		Racer.State = Racer.bFinished ? 1 : (Racer.bOut ? 2 : 3);
		Racer.Reward = 0;
		Racer.Won.Reset();
		Racer.Spoils.Reset();
		if (Racer.State == 2)
		{
			DropToPool(Racer);
		}
		else if (Racer.State == 1)
		{
			Extracted.Add(Index);
		}
	}
	Extracted.Sort([this](int32 A, int32 B) { return Racers[A].FinishTime < Racers[B].FinishTime; });
	for (int32 K = 0; K < Extracted.Num(); ++K)
	{
		FEXRacer& Racer = Racers[Extracted[K]];
		Racer.Reward = EXMeta::PlaceReward(K + 1) + EXMeta::ExtractedBonus + CheckpointPrize * Racer.Checkpoint
			+ (Racer.Checkpoint >= CheckpointCount ? AllCheckpointsPrize : 0);
	}
	// The piggy bank by order of arrival (Docs/VISAO_JOGO.md): every round the first extractor picks first, so it gets the
	// best pieces; then the second, and so on. The pieces run out, the sharing stops.
	TArray<FEXItem> Loot = PoolItems;
	Loot.Sort([](const FEXItem& A, const FEXItem& B) { return A.Value > B.Value; });
	const int32 Count = Extracted.Num();
	for (int32 K = 0; K < Loot.Num() && Count > 0; ++K)
	{
		Racers[Extracted[K % Count]].Won.Add(Loot[K]);
	}

	// The player's profile: not in the automated test.
	const int32 MeIndex = Racers.IndexOfByPredicate([](const FEXRacer& Racer) { return Racer.bPlayer; });
	// The results screen's summary: what the expedition paid and what changed hands.
	Summary = FEXRaceSummary();
	if (Racers.IsValidIndex(MeIndex))
	{
		const FEXRacer& Mine = Racers[MeIndex];
		Summary.bValid = true;
		Summary.State = Mine.State;
		Summary.Field = Racers.Num();
		Summary.Time = Mine.bFinished ? Mine.FinishTime : RaceTime;
		Summary.DistanceM = Mine.bFinished ? RouteLengthM : (Mine.bOut ? Mine.OutAtM : (IsValid(Mine.Craft) ? Mine.Craft->GetRaceProgressM() : 0.0f));
		Summary.Checkpoints = Mine.Checkpoint;
		Summary.CheckpointCount = CheckpointCount;
		Summary.PoolValue = Pool;
		Summary.Won = Mine.Won;
		Summary.Spoils = Mine.Spoils;
		const int32 Place = Extracted.IndexOfByKey(MeIndex);
		if (Mine.State == 1 && Place != INDEX_NONE)
		{
			Summary.PlaceReward = EXMeta::PlaceReward(Place + 1);
			Summary.ExtractBonus = EXMeta::ExtractedBonus;
			Summary.CheckpointReward = CheckpointPrize * Mine.Checkpoint + (Mine.Checkpoint >= CheckpointCount ? AllCheckpointsPrize : 0);
		}
		if (Mine.State == 2)
		{
			Summary.Lost = Mine.Dropped;
		}
		for (const FEXItem& Item : Mine.Modules)
		{
			if (Item.IsValid() && Item.Serial == Mine.Insured)
			{
				Summary.Saved = Item;
			}
		}
		Summary.Total = Mine.Reward;
	}
	if (bTest || !Racers.IsValidIndex(MeIndex) || !IsValid(Racers[MeIndex].Craft))
	{
		return;
	}
	const FEXRacer& Me = Racers[MeIndex];
	AEXHoverCraft* Player = Me.Craft;
	UEXProfileSave* Profile = Player->GetProfile();
	if (!Profile)
	{
		return;
	}
	const bool bDestroyed = Me.State == 2;
	int32 Gained = Me.Reward;
	if (bDestroyed)
	{
		// The lost pieces leave the profile; the consumables carried are gone (they left the stock at the start).
		for (const FEXItem& Item : Me.Dropped)
		{
			PlayerNews.Add(FString::Printf(TEXT("Perdeste: %s"), *EXMeta::ItemLabel(Item)));
			Profile->RemoveItem(Item.Serial);
		}
	}
	else
	{
		for (const FEXQuickSlot& Quick : Player->GetQuickSlots())
		{
			Profile->AddStock(static_cast<EEXConsumable>(Quick.Kind), Quick.Count);
		}
	}
	if (Me.State == 1)
	{
		const int32 Place = 1 + Extracted.IndexOfByKey(MeIndex);
		PlayerNews.Insert(FString::Printf(TEXT("EXTRACTED em %d.\u00BA lugar: +%d STARDUST"), Place, Me.Reward), 0);
		if (!Profile->bFirstExtractionPaid)
		{
			Profile->bFirstExtractionPaid = true;
			Gained += EXMeta::FirstExtractionBonus;
			Summary.FirstBonus = EXMeta::FirstExtractionBonus;
			Summary.Total = Gained;
			PlayerNews.Add(FString::Printf(TEXT("Primeira extra\u00E7\u00E3o: +%d STARDUST"), EXMeta::FirstExtractionBonus));
		}
		// The pieces change hands with their rolls and value; each takes a serial of this profile.
		for (const TArray<FEXItem>* List : { &Me.Spoils, &Me.Won })
		{
			for (const FEXItem& Got : *List)
			{
				FEXItem Item = Got;
				Item.Serial = Profile->NextSerial++;
				Profile->Items.Add(Item);
				PlayerNews.Add(FString::Printf(TEXT("%s: %s (%s)"), List == &Me.Spoils ? TEXT("Esp\u00F3lio de vit\u00F3ria") : TEXT("Do porquinho"),
					*EXMeta::ItemLabel(Item), *EXMeta::RarityName(static_cast<EEXRarity>(Item.Rarity))));
			}
		}
		++Profile->Extractions;
		Profile->BestPlace = Profile->BestPlace == 0 ? Place : FMath::Min(Profile->BestPlace, Place);
	}
	else if (bDestroyed)
	{
		PlayerNews.Insert(FString(TEXT("DESTRU\u00CDDA: as pe\u00E7as perdidas foram para o porquinho")), 0);
	}
	else
	{
		PlayerNews.Insert(FString(TEXT("STRANDED: ainda a caminho de B, ficas com tudo e n\u00E3o ganhas nada")), 0);
	}
	Profile->Stardust += Gained;
	Profile->LastReward = bDestroyed ? -Me.LostValue : Gained;
	Profile->LastNews = PlayerNews;
	++Profile->Expeditions;
	EXEconomy::RollShop(Profile);
	EXEconomy::SanitizeQuick(Profile);
	EXEconomy::Save(Profile);
}

void AEXRaceDirector::Inspect(float DeltaSeconds)
{
	const FEXRacer* Me = Racers.FindByPredicate([](const FEXRacer& R) { return R.bPlayer; });
	if (!Me || !IsValid(Me->Craft) || RaceTime < 4.0f || Route.Num() < 2)
	{
		return;
	}
	AEXHoverCraft* Craft = Me->Craft;
	const FVector P = Craft->GetActorLocation();
	const int32 I = FMath::Clamp(Craft->GetRouteIndex(), 0, Route.Num() - 1);
	const float AlongM = I * 5.0f;
	if (Me->bFinished || Me->bOut)
	{
		if (Me->bOut && !InspCount.Contains(TEXT("DESTRUIDA")))
		{
			InspectNote(TEXT("DESTRUIDA"), P, AlongM, TEXT("a nave ficou sem casco"), true);
		}
		return;
	}
	const float Kmh = Craft->GetSpeedKmh();
	// Stuck: slow for 4 s. Written down, then put back on the line so the run goes on.
	InspStuck = Kmh < 40.0f ? InspStuck + DeltaSeconds : 0.0f;
	if (InspStuck > 4.0f)
	{
		InspectNote(TEXT("PRESA"), P, AlongM, FString::Printf(TEXT("%.0f km/h ha 4 s"), Kmh), true);
		InspStuck = 0.0f;
		Craft->PutBackOnLine();
	}
	// Off the track: further from the line than the road's half width (+12 m) for 2 s.
	const TArray<float>& HalfWidths = Craft->GetMapRouteHalfWidth();
	const float HalfW = HalfWidths.IsValidIndex(I) && HalfWidths[I] >= 4.0f ? HalfWidths[I] : 30.0f;
	const float Lateral = FVector2D::Distance(FVector2D(P.X, P.Y) / RaceCmPerM, Route[I]);
	InspOff = Lateral > HalfW + 12.0f ? InspOff + DeltaSeconds : FMath::Min(InspOff, 0.0f);
	if (InspOff > 2.0f)
	{
		InspectNote(TEXT("FORA_DA_PISTA"), P, AlongM, FString::Printf(TEXT("%.0f m da linha (meia largura %.0f m)"), Lateral, HalfW), true);
		InspOff = -6.0f;
	}
	// Hits: the hull drops by more than 4 in a frame.
	const float Hull = Craft->GetHull();
	if (InspHull >= 0.0f && InspHull - Hull > 4.0f)
	{
		InspectNote(TEXT("EMBATE"), P, AlongM, FString::Printf(TEXT("-%.0f de casco a %.0f km/h"), InspHull - Hull, InspKmh), true);
	}
	InspHull = Hull;
	InspKmh = Kmh;
	// Falls: well below the line's height (a hole, a missing floor, under the map).
	const TArray<float>& Heights = Craft->GetMapRouteZ();
	if (Heights.IsValidIndex(I) && P.Z / RaceCmPerM < Heights[I] - 25.0f)
	{
		InspectNote(TEXT("QUEDA"), P, AlongM, FString::Printf(TEXT("%.0f m abaixo da linha"), Heights[I] - P.Z / RaceCmPerM), true);
	}
	// Long jumps: more than 4 s in the air (a jump that throws the ship off, or an invisible ramp).
	InspAir = (Heights.IsValidIndex(I) && P.Z / RaceCmPerM > Heights[I] + 6.0f) ? InspAir + DeltaSeconds : 0.0f;
	if (InspAir > 4.0f)
	{
		InspectNote(TEXT("SALTO_LONGO"), P, AlongM, TEXT("mais de 4 s no ar"), true);
		InspAir = -10.0f;
	}
	// Slow frames.
	if (DeltaSeconds > 0.05f)
	{
		InspectNote(TEXT("FPS_BAIXO"), P, AlongM, FString::Printf(TEXT("%.0f fps"), 1.0f / DeltaSeconds), false);
	}
	// The next gate: once, 150-450 m before it, it must be in sight from the cockpit (nothing in the way of its bar).
	const int32 Next = Me->Checkpoint;
	const AEXCheckpointGate* Gate = GateActors.IsValidIndex(Next) ? GateActors[Next].Get() : (Next == GateActors.Num() ? FinishGate.Get() : nullptr);
	if (Gate && InspGateChecked < Next)
	{
		const FVector Bar = Gate->GetActorLocation() + FVector(0.0f, 0.0f, 1500.0f);
		const float Dist = FVector::Dist(P, Bar) / RaceCmPerM;
		if (Dist < 450.0f && Dist > 150.0f)
		{
			InspGateChecked = Next;
			FHitResult Hit;
			FCollisionQueryParams Query(SCENE_QUERY_STAT(EXInspect), true, Craft);
			if (GetWorld()->LineTraceSingleByChannel(Hit, P + FVector(0.0f, 0.0f, 300.0f), Bar, ECC_Visibility, Query) && Hit.GetActor() != Gate)
			{
				InspectNote(TEXT("PORTAO_TAPADO"), P, AlongM, FString::Printf(TEXT("portao %d escondido a %.0f m (tapado por %s)"), Next + 1, Dist,
					Hit.GetActor() ? *Hit.GetActor()->GetName() : TEXT("terreno")), true);
			}
			if (Heights.IsValidIndex(I) && FMath::Abs(Gate->GetActorLocation().Z / RaceCmPerM - Heights[I]) > 40.0f)
			{
				InspectNote(TEXT("PORTAO_FORA"), P, AlongM, FString::Printf(TEXT("portao %d a %.0f m de altura da linha"), Next + 1,
					Gate->GetActorLocation().Z / RaceCmPerM - Heights[I]), false);
			}
		}
	}
	if (MissedGate > 0 && !InspCount.Contains(FString::Printf(TEXT("FALHOU_%d"), MissedGate)))
	{
		InspCount.Add(FString::Printf(TEXT("FALHOU_%d"), MissedGate), 1);
		InspectNote(TEXT("PORTAO_FALHADO"), P, AlongM, FString::Printf(TEXT("o piloto automatico falhou o portao %d"), MissedGate), true);
	}
}

void AEXRaceDirector::InspectNote(const TCHAR* Kind, const FVector& Where, float AlongM, const FString& Detail, bool bShot)
{
	// One note of a kind per 150 m of track (a long scrape is one problem, not sixty).
	const FString Key(Kind);
	if (const float* Last = InspLastAt.Find(Key))
	{
		if (FMath::Abs(AlongM - *Last) < 150.0f)
		{
			return;
		}
	}
	InspLastAt.Add(Key, AlongM);
	InspCount.FindOrAdd(Key) += 1;
	FString Shot;
	if (bShot && InspShots < 200)
	{
		Shot = FString::Printf(TEXT("insp_%03d_%s.png"), ++InspShots, Kind);
		FScreenshotRequest::RequestScreenshot(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Inspect"), Shot), true, false);
	}
	const FString Line = FString::Printf(TEXT("%7.1f s  %7.0f m  %-15s  x=%.0f y=%.0f z=%.0f (m)  %s  %s"), RaceTime, AlongM, Kind,
		Where.X / RaceCmPerM, Where.Y / RaceCmPerM, Where.Z / RaceCmPerM, *Detail, *Shot);
	InspLines.Add(Line);
	UE_LOG(LogTemp, Display, TEXT("EXINSPECT %s"), *Line);
}

void AEXRaceDirector::WriteInspectReport() const
{
	FString Text = FString::Printf(TEXT("INSPECAO DA PISTA  %s  (%.0f m, %d portoes, %.0f s)\n\nRESUMO\n"),
		*FDateTime::Now().ToString(), RouteLengthM, GateActors.Num() + 1, RaceTime);
	for (const TPair<FString, int32>& Pair : InspCount)
	{
		if (!Pair.Key.StartsWith(TEXT("FALHOU_")))
		{
			Text += FString::Printf(TEXT("  %-15s %d\n"), *Pair.Key, Pair.Value);
		}
	}
	Text += TEXT("\nPROBLEMAS (tempo, distancia na pista, tipo, posicao, detalhe, foto)\n");
	for (const FString& Line : InspLines)
	{
		Text += Line + TEXT("\n");
	}
	const FString Path = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Inspect"), TEXT("relatorio.txt"));
	FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8);
	UE_LOG(LogTemp, Display, TEXT("EXINSPECT relatorio em %s (%d problemas)"), *Path, InspLines.Num());
}
