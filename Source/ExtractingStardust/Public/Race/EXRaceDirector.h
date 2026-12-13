#pragma once

#include "CoreMinimal.h"
#include "Game/EXMeta.h"
#include "GameFramework/Actor.h"
#include "EXRaceDirector.generated.h"

class AEXHoverCraft;
class AEXCheckpointGate;
class AEXBoostArrows;
class AEXTrackSigns;

/** A checkpoint gate on the race line: its middle (m), the floor's half width there (m) and how far along the line. */
struct FEXGate
{
	FVector2D Centre = FVector2D::ZeroVector;
	float HalfW = 30.0f;
	float AlongM = 0.0f;
};

/** The game modes (Docs/MODOS_DE_JOGO.md): alone against the clock, against 15 bots, or the hangar showroom. */
UENUM()
enum class EEXRaceMode : uint8
{
	Solo,
	Bots,
	Hangar
};

/** One craft in the race, for the standings and the HUD. */
USTRUCT()
struct FEXRacer
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<AEXHoverCraft> Craft;

	FString Name;
	bool bPlayer = false;
	bool bFinished = false;
	bool bOut = false;
	float FinishTime = 0.0f;
	/** The modules carried, by EEXFamily (an empty item is the stock part): real pieces, for bots too. */
	TArray<FEXItem> Modules;
	/** The insured module (never lost). */
	int32 Insured = 0;
	/** Extraction result: 0 still racing, 1 EXTRACTED, 2 DESTROYED, 3 STRANDED. */
	uint8 State = 0;
	/** STARDUST earned at the end (the reward for the place and the EXTRACTED bonus). */
	int32 Reward = 0;
	/** What a destroyed craft lost to the pool (STARDUST value), and the pieces an extractor won from it. */
	int32 LostValue = 0;
	TArray<FEXItem> Won;
	/** Where it dropped out (m along the race line). */
	float OutAtM = 0.0f;
	/** Checkpoints passed (one every ~2.5 km of the race line). */
	int32 Checkpoint = 0;
	/** Bots still racing when the race ends get a finishing time from their pace (as in the Unity version). */
	bool bProjected = false;
	/** A bot's cargo: loose modules it carries (EXMeta::RollBotCargo). */
	TArray<FEXItem> Cargo;
	/** What it dropped into the piggy bank when destroyed (all its modules but the insured one, and all its cargo). */
	TArray<FEXItem> Dropped;
	bool bDropped = false;
	/** The victory spoils: the best of the cargo of the racers it beat (top three extractors: 3, 2 and 1 pieces). */
	TArray<FEXItem> Spoils;
};

/** The player's expedition for the results screen: victory (EXTRACTED) or defeat (DESTROYED / STRANDED), what it paid
 *  and what changed hands. Filled when the race ends. */
struct FEXRaceSummary
{
	bool bValid = false;
	/** 1 EXTRACTED, 2 DESTROYED, 3 STRANDED. */
	uint8 State = 0;
	int32 Place = 0, Field = 0;
	float Time = 0.0f, DistanceM = 0.0f;
	int32 PlaceReward = 0, ExtractBonus = 0, CheckpointReward = 0, FirstBonus = 0, Total = 0;
	int32 Checkpoints = 0, CheckpointCount = 0;
	/** Pieces won from the pool, pieces lost to it, the insured module kept. */
	TArray<FEXItem> Won, Lost;
	/** The victory spoils (from the cargo of the racers beaten), for the podium. */
	TArray<FEXItem> Spoils;
	FEXItem Saved;
	int32 PoolValue = 0;
};

/**
 * Runs a race from A to B on a map with a race line (spline tagged EXRoute): the grid (3 rows of 6 at the start of
 * the line), the countdown, the modules and quick slots from the hangar on the player's craft and real rolled modules on
 * the 15 bots of the Bots mode, eliminations, the finish at the end of the line, the standings (the survivors by
 * finishing time, then the ones left on the way by how far they got) and the extraction: rewards by place, the pieces
 * the destroyed lose to the pool and the pool shared by the extractors. Also manages the start menu and the hangar mode.
 */
UCLASS()
class EXTRACTINGSTARDUST_API AEXRaceDirector : public AActor
{
	GENERATED_BODY()

public:
	AEXRaceDirector();

	virtual void Tick(float DeltaSeconds) override;

	void Configure(EEXRaceMode InMode, int32 InBots) { Mode = InMode; BotCount = InBots; }
	/** Start on the menu (the game opened without a mode): SOLO / PELOTÃO 15 / MAPA / HANGAR / SAIR. */
	void OpenMenu();
	/** The map the menu races on (player, 2026-11-02): 0 Red Dust Divide, 1 Selva Esmeralda; the MAPA line changes it. */
	int32 GetMapChoice() const { return MapChoice; }
	FString GetMapTitle() const;
	/** True when the chosen map is the one loaded (the briefing's route is then that map's). */
	bool IsChosenMapLoaded() const;
	void StartMenuChoice(int32 Choice);
	/** The mouse over a menu line highlights it. */
	void HoverMenuChoice(int32 Choice);
	/** From the hangar: start the expedition (the Bots mode unless the menu picked Solo). */
	void LaunchExpedition();
	/** The mode the hangar's launch button starts. */
	EEXRaceMode GetLaunchMode() const { return LastRaceMode; }
	/** The piggy bank (o porquinho): the real pieces the destroyed dropped (modules and cargo), live during the race and
	 *  shared by the extractors at the end. Its STARDUST value, how many pieces, the last drop and when. */
	int32 GetPool() const { return Pool; }
	int32 GetPoolCount() const { return PoolItems.Num(); }
	int32 GetLastPoolGain() const { return LastPoolGain; }
	float GetLastPoolTime() const { return LastPoolTime; }
	/** The rivals: how many started, how many are still racing, and the value of the cargo they still carry. */
	int32 GetRivalsTotal() const;
	/** The checkpoint gates (all but B, which is the last checkpoint), and the one the player missed (1-based, 0 none). */
	int32 GetGateCount() const { return Gates.Num(); }
	float GetGateAlongM(int32 Index) const { return Gates.IsValidIndex(Index) ? Gates[Index].AlongM : 0.0f; }
	FVector2D GetGateCentre(int32 Index) const { return Gates.IsValidIndex(Index) ? Gates[Index].Centre : FVector2D::ZeroVector; }
	int32 GetMissedGate() const { return MissedGate; }
	int32 GetRivalsLeft() const;
	int32 GetCargoInPlay() const;
	/** What happened to the player's things at the end (reward, pieces won and lost), for the results. */
	const TArray<FString>& GetPlayerNews() const { return PlayerNews; }
	bool IsInMenu() const { return bMenu; }
	/** The highlighted menu line: 0 solo, 1 bots, 2 hangar, 3 quit. */
	int32 GetMenuChoice() const { return MenuChoice; }
	/** From the player's craft: -1 up, +1 down, 0 confirm. */
	void MenuInput(int32 Step);
	/** Esc in the race (player, 2026-10-30: "quero o jogo com pausa"): pauses or resumes; false when there is no race
	 *  to pause (the menu, the hangar, the results). The pause menu: 0 continue, 1 back to the menu, 2 quit. */
	bool TogglePause();
	bool IsPaused() const { return bPaused; }
	int32 GetPauseChoice() const { return PauseChoice; }

	EEXRaceMode GetMode() const { return Mode; }
	bool IsReady() const { return bReady; }
	/** Seconds left before the start (> 0 during the countdown). */
	float GetCountdown() const { return Countdown; }
	float GetRaceTime() const { return RaceTime; }
	bool IsOver() const { return bOver; }
	/** The player is past the line (finished or out) and the results are still to come. */
	bool IsPlayerDone() const { return PlayerDoneTime >= 0.0f; }
	float GetPlayerDoneTime() const { return PlayerDoneTime; }
	float GetRouteLengthM() const { return RouteLengthM; }
	/** Checkpoints along the line (every ~2.5 km) and how many the player has passed; the race time of the last one. */
	int32 GetCheckpointCount() const { return CheckpointCount; }
	int32 GetPlayerCheckpoint() const { return PlayerCheckpoint; }
	float GetLastCheckpointTime() const { return LastCheckpointTime; }
	/** STARDUST each checkpoint is worth on extraction. */
	static int32 GetCheckpointPrize();
	/** The player's expedition, for the results screen (valid once the race is over). */
	const FEXRaceSummary& GetSummary() const { return Summary; }
	/** Racers in race order (index 0 leads); refreshed every frame. */
	const TArray<FEXRacer>& GetStandings() const { return Standings; }
	/** The player's place (1-based) among all racers. */
	int32 GetPlayerPlace() const { return PlayerPlace; }
	/** Recent messages ("VORTEX #7 ficou pelo caminho"), newest last, with the race time they were posted. */
	const TArray<TPair<float, FString>>& GetFeed() const { return Feed; }

private:
	void Setup();
	void PlaceOnGrid(AEXHoverCraft* Craft, int32 Slot);
	void Post(const FString& Message);
	void UpdateStandings();
	void Finish();
	void SettleExtraction();
	/** A destroyed racer's drop into the piggy bank (once). */
	void DropToPool(FEXRacer& Racer);
	/** The gates: placed at the start (the apex of a bend or the straight between two bends, never in a cave), passed
	 *  by the player in order (returns how many), and the finish refused while one is missing. */
	void PlaceGates(const AEXHoverCraft* Player);
	int32 PlayerGates(AEXHoverCraft* Craft, int32 Passed);
	/** The track inspector (-EXInspect, jogar.ps1 -Modo Inspecao): the player's ship drives the whole route by itself and
	 *  every problem is written down with where it happened and a photo (Saved/Inspect): stuck, off the track, hits,
	 *  falls, long jumps, gates out of sight or out of place, slow frames. */
	void Inspect(float DeltaSeconds);
	void InspectNote(const TCHAR* Kind, const FVector& Where, float AlongM, const FString& Detail, bool bShot);
	void WriteInspectReport() const;
	bool GatesMissing(const FEXRacer& Racer);
	void RefreshGates(int32 Passed, int32 JustPassed);
	/** The player's craft, for the call-out sounds. */
	AEXHoverCraft* PlayerCraft() const;
	/** For testing (player, 2026-11-02): bots just ahead of the player blow up in the first seconds of the race. */
	void CrashTest();
	void ReturnToMenu();

	EEXRaceMode Mode = EEXRaceMode::Solo;
	int32 BotCount = 15;
	bool bReady = false, bStarted = false, bOver = false, bTest = false, bMenu = false;
	/** The automated test turned on stat unit / stat gpu (once). */
	bool bStatsShown = false;
	/** The start crashes (CrashTest): on unless -EXNoCrashTest, or in the automated test and the inspector. */
	bool bCrashTest = true;
	int32 CrashTestDone = 0;
	float NextCrashTestTime = 6.0f;
	int32 MenuChoice = 1;
	int32 MapChoice = 0;
	/** Opens the chosen map in the race mode when it is not the loaded one (true: the level is changing). */
	bool TravelToChosenMap(EEXRaceMode RaceMode);
	int32 Pool = 0;
	/** Serials for the bots' pieces (far from the player's). */
	int32 BotSerial = 1000000;
	FRandomStream LootRandom;
	TArray<FString> PlayerNews;
	EEXRaceMode LastRaceMode = EEXRaceMode::Bots;
	float Countdown = 4.0f, RaceTime = 0.0f, RouteLengthM = 0.0f, PlayerDoneTime = -1.0f, OverTime = 0.0f;
	int32 PlayerPlace = 1;
	int32 CheckpointCount = 1, PlayerCheckpoint = 0;
	TArray<FEXItem> PoolItems;
	int32 LastCountdownBeep = 99;
	bool bPaused = false;
	int32 PauseChoice = 0;
	TArray<FEXGate> Gates;
	UPROPERTY() TArray<TObjectPtr<AEXCheckpointGate>> GateActors;
	UPROPERTY(Transient) TObjectPtr<AEXCheckpointGate> FinishGate;
	UPROPERTY(Transient) TObjectPtr<AEXTrackSigns> TrackSigns;     // chevron boards in the bends, edge poles in the sand
	UPROPERTY(Transient) TObjectPtr<AEXBoostArrows> BoostArrows;   // the dash-panel arrows before the jumps   // B's extraction gate, shown after the last gate
	int32 MissedGate = 0, LastGateShot = -1;
	float GateNagTime = -100.0f, NextShotTime = 5.0f;
	bool bInspect = false, bFinishGateDone = false;
	float InspStuck = 0.0f, InspOff = 0.0f, InspHull = -1.0f, InspKmh = 0.0f, InspAir = 0.0f;
	int32 InspShots = 0, InspGateChecked = -1;
	TMap<FString, float> InspLastAt;
	TMap<FString, int32> InspCount;
	TArray<FString> InspLines;
	/** Frame-time statistics of a test race (-EXRaceTest), and its length (-EXRaceSeconds=). */
	float FpsTime = 0.0f, WorstDt = 0.0f, TestLimitS = 1500.0f;
	int32 FpsFrames = 0;
	int32 LastPoolGain = 0;
	float LastPoolTime = -100.0f;
	float LastCheckpointTime = -100.0f;
	FEXRaceSummary Summary;
	TArray<FVector2D> Route;

	UPROPERTY()
	TArray<FEXRacer> Racers;

	UPROPERTY()
	TArray<FEXRacer> Standings;

	TArray<TPair<float, FString>> Feed;
};
