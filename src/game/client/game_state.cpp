#include "game_state.h"

#include "map_context.h"

#include <base/mem.h>
#include <base/str.h>

#include <engine/client.h>
#include <engine/sessions.h>

#include <generated/protocol.h>

#include <game/client/prediction/entities/character.h>
#include <game/map_door_collision.h>

#include <algorithm>
#include <type_traits>
#include <utility>

void CGameState::CParticleSystemState::Reset()
{
	m_FrictionFraction = 0.0f;
	m_LastRenderTime = 0;
	m_TimeInitialized = false;
	ClearParticles();
}

void CGameState::CParticleSystemState::ClearParticles()
{
	m_NumParticles = 0;
	m_aFirstPart.fill(-1);
	if(m_vParticles.empty())
	{
		m_FirstFree = -1;
		return;
	}

	for(int i = 0; i < MAX_PARTICLES; i++)
	{
		m_vParticles[i].m_PrevPart = i - 1;
		m_vParticles[i].m_NextPart = i + 1;
	}
	m_vParticles[0].m_PrevPart = 0;
	m_vParticles[MAX_PARTICLES - 1].m_NextPart = -1;
	m_FirstFree = 0;
}

bool CGameState::CParticleSystemState::Add(int Group, const CParticle &Particle, float TimePassed)
{
	if(Group < 0 || Group >= NUM_GROUPS)
		return false;
	if(m_vParticles.empty())
	{
		// Only the pool is new here; the clock the particles move on keeps running.
		m_vParticles.resize(MAX_PARTICLES);
		ClearParticles();
	}
	if(m_FirstFree == -1)
		return false;

	const int Id = m_FirstFree;
	m_FirstFree = m_vParticles[Id].m_NextPart;
	if(m_FirstFree != -1)
		m_vParticles[m_FirstFree].m_PrevPart = -1;

	m_vParticles[Id] = Particle;
	m_vParticles[Id].m_PrevPart = -1;
	m_vParticles[Id].m_NextPart = m_aFirstPart[Group];
	if(m_aFirstPart[Group] != -1)
		m_vParticles[m_aFirstPart[Group]].m_PrevPart = Id;
	m_aFirstPart[Group] = Id;
	m_vParticles[Id].m_Life = TimePassed;
	m_NumParticles++;
	return true;
}

void CGameState::CEffectClockState::Reset()
{
	m_Add5hz = false;
	m_LastUpdate5hz = 0;
	m_Add50hz = false;
	m_LastUpdate50hz = 0;
	m_Add100hz = false;
	m_LastUpdate100hz = 0;
	m_SkidSoundTimer = 0;
}

void CGameState::CEffectClockState::Update(int64_t Now, int64_t TimeFrequency, float Speed)
{
	auto UpdateClock = [Now, TimeFrequency, Speed](bool &Add, int64_t &LastUpdate, int Frequency) {
		Add = (Now - LastUpdate) / static_cast<float>(TimeFrequency) * Speed > 1.0f / Frequency;
		if(Add)
			LastUpdate = Now;
	};
	UpdateClock(m_Add5hz, m_LastUpdate5hz, 5);
	UpdateClock(m_Add50hz, m_LastUpdate50hz, 50);
	UpdateClock(m_Add100hz, m_LastUpdate100hz, 100);
}

bool CGameState::CEffectClockState::TrySkidSound(int64_t Now, int64_t TimeFrequency)
{
	if(Now - m_SkidSoundTimer <= TimeFrequency / 10)
		return false;
	m_SkidSoundTimer = Now;
	return true;
}

void CGameState::CSceneClockState::Reset()
{
	m_AnimationTime = 0.0f;
	m_GameTickTime = 0.0f;
	m_PredIntraTick = 0.0f;
	m_LastUpdateTime = 0;
	m_Initialized = false;
}

void CGameState::CSceneClockState::Update(int64_t Now, int64_t TimeFrequency, float Speed, float GameTickTime, float PredIntraTick)
{
	if(!m_Initialized)
	{
		m_LastUpdateTime = Now;
		m_GameTickTime = GameTickTime;
		m_PredIntraTick = PredIntraTick;
		m_Initialized = true;
		return;
	}

	if(Now >= m_LastUpdateTime)
		m_AnimationTime += (Now - m_LastUpdateTime) / static_cast<float>(TimeFrequency) * Speed;
	m_LastUpdateTime = Now;
	if(Speed != 0.0f)
	{
		m_GameTickTime = GameTickTime;
		m_PredIntraTick = PredIntraTick;
	}
}

void CGameState::CDamageIndicatorState::Reset()
{
	m_vItems.clear();
	m_LastUpdateTime = 0;
	m_TimeInitialized = false;
}

void CGameState::CDamageIndicatorState::Create(vec2 Pos, vec2 Dir, int OwnerClientId, float Alpha, float StartAngle)
{
	if(m_vItems.size() >= MAX_ITEMS)
		return;

	CItem &Item = m_vItems.emplace_back();
	Item.m_Pos = Pos;
	Item.m_Dir = -Dir;
	Item.m_RemainingLife = 0.75f;
	Item.m_StartAngle = StartAngle;
	Item.m_Color = ColorRGBA(1.0f, 1.0f, 1.0f, Alpha);
	Item.m_OwnerClientId = OwnerClientId;
}

void CGameState::CDamageIndicatorState::Update(float DeltaTime)
{
	for(CItem &Item : m_vItems)
		Item.m_RemainingLife -= DeltaTime;
	m_vItems.erase(std::remove_if(m_vItems.begin(), m_vItems.end(), [](const CItem &Item) { return Item.m_RemainingLife <= 0.0f; }), m_vItems.end());
}

void CGameState::CDamageIndicatorState::Advance(int64_t Now, int64_t TimeFrequency, float Speed)
{
	if(!m_TimeInitialized)
	{
		m_LastUpdateTime = Now;
		m_TimeInitialized = true;
		return;
	}
	if(Now >= m_LastUpdateTime && TimeFrequency > 0)
		Update((Now - m_LastUpdateTime) / static_cast<float>(TimeFrequency) * Speed);
	m_LastUpdateTime = Now;
}

void CGameState::CInputState::Reset()
{
	m_MouseOnAction = false;
	m_MousePos = vec2(0.0f, 0.0f);
	m_MousePosOnAction = vec2(0.0f, 0.0f);
	m_TargetPos = vec2(0.0f, 0.0f);
	m_MouseInputType = EMouseInputType::ABSOLUTE;
	m_InputData = {};
	m_LastData = {};
	m_InputDirectionLeft = 0;
	m_InputDirectionRight = 0;
	m_ShowHookColl = 0;
	m_aAmmoCount.fill(0);
	m_LastSendTime = 0;
}

void CGameState::CInputState::ReleaseGameplay()
{
	m_LastData.m_Direction = 0;
	if((m_LastData.m_Fire & 1) != 0)
		m_LastData.m_Fire++;
	m_LastData.m_Fire &= INPUT_STATE_MASK;
	m_LastData.m_Jump = 0;
	m_LastData.m_Hook = 0;
	m_InputData = m_LastData;
	m_InputDirectionLeft = 0;
	m_InputDirectionRight = 0;
}

void CGameState::CRaceMessageState::Reset()
{
	m_CheckpointDiff = 0.0f;
	m_FinishDiff = 0.0f;
	m_DDRaceTime = 0;
	m_FinishReceivedTick = 0;
	m_CheckpointReceivedTick = 0;
	m_ShowFinish = false;
}

void CGameState::CRaceMessageState::ApplyDDRaceTime(int Time, int Check, bool Finish, int Tick)
{
	m_DDRaceTime = Time;
	m_ShowFinish = Finish;
	if(Finish)
	{
		m_FinishDiff = Check / 100.0f;
		m_FinishReceivedTick = Tick;
	}
	else
	{
		m_CheckpointDiff = Check / 100.0f;
		m_CheckpointReceivedTick = Tick;
	}
}

void CGameState::CRaceMessageState::ApplyLegacyRecord(int Time, int Check, int Tick)
{
	m_DDRaceTime = Time;
	m_FinishReceivedTick = Tick;
	if(Check != 0)
	{
		m_CheckpointDiff = Check / 100.0f;
		m_CheckpointReceivedTick = Tick;
	}
}

void CGameState::CRuntimeState::Reset()
{
	m_ServerMode = SERVERMODE_PURE;
	m_LastNewPredictedTick = -1;
	m_CheckInfo = -1;
	m_LocalTuneZone = -1;
	m_ReceivedTuning = false;
	m_ExpectingTuningForZone = -1;
	m_ExpectingTuningSince = 0;
	m_CurrentTuning = CTuningParams::DEFAULT;
	m_NextChangeInfo = -1;
	m_DDRaceMsgSent = false;
	m_ShowOthers = -1;
	m_EnableSpectatorCount = -1;
	m_SwitchStateTeam = -1;
	m_PlayerRecord = -1.0f;
	m_LegacyPredictedTick = -1;
	m_LastRoundStartTick = -1;
	m_LastRaceTick = -1;
	m_aStrongHookLastUpdateTick.fill(0);
	m_CharOrder.Reset();
	m_aFlagDropTick.fill(0);
	m_LastFlagCarrierRed = -4;
	m_LastFlagCarrierBlue = -4;
	m_aLastPredictedPosition.fill(vec2(0.0f, 0.0f));
	m_aLastPredictedActive.fill(false);
	m_GameOver = false;
	m_GamePaused = false;
	m_ReceivedDDNetPlayer = false;
	m_ReceivedDDNetPlayerFinishTimes = false;
	m_ReceivedDDNetPlayerFinishTimesMillis = false;
	m_Input.Reset();
}

void CGameState::CProtocol7ClientState::Reset()
{
	m_Active = false;
	for(auto &aSkinPartName : m_aaSkinPartNames)
		aSkinPartName[0] = '\0';
	std::fill(std::begin(m_aUseCustomColors), std::end(m_aUseCustomColors), 0);
	std::fill(std::begin(m_aSkinPartColors), std::end(m_aSkinPartColors), 0);
	m_PlayerFlags = 0;
}

void CGameState::Reset()
{
	m_LocalClientId = -1;
	m_SnapshotTick = 0;
	m_aTuning.fill(CTuningParams::DEFAULT);
	mem_reset(m_aClients);
	m_vClientIdentities.assign(MAX_CLIENTS, {});
	for(CEvolvedCharacter &Evolved : m_aEvolvedCharacters)
		Evolved = CEvolvedCharacter();
	m_vClientEmoticons.assign(MAX_CLIENTS, {});
	for(CClientEmoticonState &Emoticon : m_vClientEmoticons)
		Emoticon.Reset();
	m_vRenderedClients.assign(MAX_CLIENTS, {});
	m_vClientPredictionHistory.assign(MAX_CLIENTS, {});
	mem_reset(m_aPredictedClients);
	m_vSnappedCharacters.assign(MAX_CLIENTS, {});
	m_vEvolvedCharacters.assign(MAX_CLIENTS, {});
	for(CNetObj_Character &Character : m_vEvolvedCharacters)
		Character.m_Tick = -1;
	for(CProtocol7ClientState &Client : m_aProtocol7Clients)
		Client.Reset();
	m_vEntities.clear();
	m_HasGameInfo = false;
	m_GameInfo = {};
	m_HasSpectatorInfo = false;
	m_SpectatorInfo = {};
	m_HasSpectatorCount = false;
	m_SpectatorCount = {};
	m_HasDDNetSpectatorInfo = false;
	m_DDNetSpectatorInfo = {};
	m_CoreGameInfo = {};
	m_Teams.Reset();
	m_FullyPredicted = false;
	m_GameWorld.Clear();
	m_GameWorld.m_WorldConfig = {};
	m_GameWorld.m_WorldConfig.m_InfiniteAmmo = true;
	m_PredictedWorld.CopyWorld(&m_GameWorld);
	m_PrevPredictedWorld.CopyWorld(&m_PredictedWorld);
	m_Runtime.Reset();
	m_EffectClock.Reset();
	m_SceneClock.Reset();
	m_Particles.Reset();
	m_DamageIndicators.Reset();
	m_RaceMessages.Reset();
}

void CGameState::InitPrediction(CMapContext &MapContext)
{
	std::copy(MapContext.TuningList(), MapContext.TuningList() + TuneZone::NUM, m_aTuning.begin());
	m_GameWorld.Init(MapContext.Collision(), m_aTuning.data(), MapContext.MapBugs(), &MapContext.GameConfig());
	m_GameWorld.m_Core.InitSwitchers(MapContext.Collision()->m_HighestSwitchNumber);
	m_PredictionInitialized = true;
	m_MapDoorsBuilt = false;
	UpdatePhysicsRules();
	RebuildGameWorld();
}

CPhysicsRules PredictedPhysicsRules(const CGameInfo &GameInfo, const CConfig &GameConfig)
{
	if(!GameInfo.m_PredictDDRace)
		return CPhysicsRules();
	const bool OldLaser = GameInfo.m_OldLaserKnown ? GameInfo.m_OldLaser : GameConfig.m_SvOldLaser;
	return CPhysicsRules::DDNet(GameConfig.m_SvOldTeleportHook, GameConfig.m_SvOldTeleportWeapons, GameConfig.m_SvHit, OldLaser, GameInfo.m_NoWeakHookAndBounce, GameConfig.m_SvDeepfly, GameConfig.m_SvDestroyLasersOnDeath);
}

void CGameState::UpdatePhysicsRules()
{
	// the map's settings are only there once the prediction is initialised
	if(m_PredictionInitialized)
		m_GameWorld.m_Core.m_PhysicsRules = PredictedPhysicsRules(m_CoreGameInfo, *m_GameWorld.GameConfig());
}

void CGameState::EvolveCharacter(CNetObj_Character &Character, int Tick)
{
	CWorldCore TempWorld;
	CCharacterCore TempCore{};
	CTeamsCore TempTeams{};
	TempCore.Init(&TempWorld, m_GameWorld.Collision(), &TempTeams);
	TempCore.Read(&Character);
	TempCore.m_ActiveWeapon = Character.m_Weapon;
	while(Character.m_Tick < Tick)
	{
		Character.m_Tick++;
		TempCore.Tick(false);
		TempCore.Move();
		TempCore.Quantize();
	}
	TempCore.Write(&Character);
}

void CGameState::ApplySnapshot(const ISessions &Sessions, CSessionId SessionId, int Conn)
{
	const int NumItems = Sessions.SnapNumItems(SessionId, Conn, ISessions::SNAP_CURRENT);
	std::array<CClientSnapshot, MAX_CLIENTS> aClients = {};
	std::vector<CEntitySnapshot> vEntities;
	CNetObj_GameInfo GameInfo = {};
	bool HasGameInfo = false;
	CNetObj_SpectatorInfo SpectatorInfo = {};
	bool HasSpectatorInfo = false;
	CNetObj_SpectatorCount SpectatorCount = {};
	bool HasSpectatorCount = false;
	std::vector<CEntitySnapshot> vEntityEx;
	CNetObj_DDNetSpectatorInfo DDNetSpectatorInfo = {};
	bool HasDDNetSpectatorInfo = false;
	for(int i = 0; i < NumItems; i++)
	{
		const ISessions::CSnapItem Item = Sessions.SnapGetItem(SessionId, Conn, ISessions::SNAP_CURRENT, i);
		if(Item.m_Type == NETOBJTYPE_GAMEINFO)
		{
			HasGameInfo = true;
			GameInfo = *static_cast<const CNetObj_GameInfo *>(Item.m_pData);
		}
		else if(Item.m_Type == NETOBJTYPE_SPECTATORINFO)
		{
			HasSpectatorInfo = true;
			SpectatorInfo = *static_cast<const CNetObj_SpectatorInfo *>(Item.m_pData);
		}
		else if(Item.m_Type == NETOBJTYPE_SPECTATORCOUNT)
		{
			HasSpectatorCount = true;
			SpectatorCount = *static_cast<const CNetObj_SpectatorCount *>(Item.m_pData);
		}
		else if(Item.m_Type == NETOBJTYPE_DDNETSPECTATORINFO)
		{
			HasDDNetSpectatorInfo = true;
			DDNetSpectatorInfo = *static_cast<const CNetObj_DDNetSpectatorInfo *>(Item.m_pData);
		}
		else if(Item.m_Type == NETOBJTYPE_ENTITYEX)
		{
			CEntitySnapshot Entity;
			Entity.m_Id = Item.m_Id;
			Entity.m_Type = Item.m_Type;
			Entity.m_HasEntityEx = true;
			Entity.m_EntityEx = *static_cast<const CNetObj_EntityEx *>(Item.m_pData);
			vEntityEx.push_back(std::move(Entity));
		}
		else if(Item.m_Type == NETOBJTYPE_GAMEDATA || Item.m_Type == NETOBJTYPE_FLAG || Item.m_Type == NETOBJTYPE_PICKUP || Item.m_Type == NETOBJTYPE_DDNETPICKUP || Item.m_Type == NETOBJTYPE_LASER || Item.m_Type == NETOBJTYPE_DDNETLASER || Item.m_Type == NETOBJTYPE_PROJECTILE || Item.m_Type == NETOBJTYPE_DDRACEPROJECTILE || Item.m_Type == NETOBJTYPE_DDNETPROJECTILE)
		{
			CEntitySnapshot Entity;
			Entity.m_Id = Item.m_Id;
			Entity.m_Type = Item.m_Type;
			const auto *pData = static_cast<const unsigned char *>(Item.m_pData);
			Entity.m_vData.assign(pData, pData + Item.m_DataSize);
			if(const auto *pPrevData = static_cast<const unsigned char *>(Sessions.SnapFindItem(SessionId, Conn, ISessions::SNAP_PREV, Item.m_Type, Item.m_Id)))
				Entity.m_vPrevData.assign(pPrevData, pPrevData + Item.m_DataSize);
			vEntities.push_back(std::move(Entity));
		}
		else if(Item.m_Id >= 0 && Item.m_Id < MAX_CLIENTS)
		{
			CClientSnapshot &SnapshotClient = aClients[Item.m_Id];
			switch(Item.m_Type)
			{
			case NETOBJTYPE_PLAYERINFO:
				SnapshotClient.m_Active = true;
				SnapshotClient.m_HasPlayerInfo = true;
				SnapshotClient.m_PlayerInfo = *static_cast<const CNetObj_PlayerInfo *>(Item.m_pData);
				if(Sessions.SnapFindItem(SessionId, Conn, ISessions::SNAP_PREV, NETOBJTYPE_PLAYERINFO, Item.m_Id))
				{
					SnapshotClient.m_HasPrevPlayerInfo = true;
				}
				break;
			case NETOBJTYPE_CLIENTINFO:
				SnapshotClient.m_Active = true;
				SnapshotClient.m_HasClientInfo = true;
				SnapshotClient.m_ClientInfo = *static_cast<const CNetObj_ClientInfo *>(Item.m_pData);
				break;
			case NETOBJTYPE_CHARACTER:
				SnapshotClient.m_Active = true;
				SnapshotClient.m_HasCharacter = true;
				SnapshotClient.m_Character = *static_cast<const CNetObj_Character *>(Item.m_pData);
				if(const auto *pPrev = static_cast<const CNetObj_Character *>(Sessions.SnapFindItem(SessionId, Conn, ISessions::SNAP_PREV, NETOBJTYPE_CHARACTER, Item.m_Id)))
				{
					SnapshotClient.m_HasPrevCharacter = true;
					SnapshotClient.m_PrevCharacter = *pPrev;
					const bool EvolvePrev = Sessions.PrevGameTick(SessionId, Conn) - SnapshotClient.m_PrevCharacter.m_Tick <= 3 * Sessions.GameTickSpeed();
					const bool EvolveCur = Sessions.GameTick(SessionId, Conn) - SnapshotClient.m_Character.m_Tick <= 3 * Sessions.GameTickSpeed();
					if(EvolveCur && m_vEvolvedCharacters[Item.m_Id].m_Tick == Sessions.PrevGameTick(SessionId, Conn))
					{
						if(mem_comp(&SnapshotClient.m_PrevCharacter, &m_vSnappedCharacters[Item.m_Id], sizeof(CNetObj_Character)) == 0)
							SnapshotClient.m_PrevCharacter = m_vEvolvedCharacters[Item.m_Id];
						if(mem_comp(&SnapshotClient.m_Character, &m_vSnappedCharacters[Item.m_Id], sizeof(CNetObj_Character)) == 0)
							SnapshotClient.m_Character = m_vEvolvedCharacters[Item.m_Id];
					}
					if(m_PredictionInitialized && EvolvePrev && SnapshotClient.m_PrevCharacter.m_Tick)
						EvolveCharacter(SnapshotClient.m_PrevCharacter, Sessions.PrevGameTick(SessionId, Conn));
					if(m_PredictionInitialized && EvolveCur && SnapshotClient.m_Character.m_Tick)
						EvolveCharacter(SnapshotClient.m_Character, Sessions.GameTick(SessionId, Conn));
					m_vSnappedCharacters[Item.m_Id] = *static_cast<const CNetObj_Character *>(Item.m_pData);
					m_vEvolvedCharacters[Item.m_Id] = SnapshotClient.m_Character;
				}
				else
					m_vEvolvedCharacters[Item.m_Id].m_Tick = -1;
				break;
			case NETOBJTYPE_DDNETCHARACTER:
				SnapshotClient.m_HasExtendedCharacter = true;
				SnapshotClient.m_ExtendedCharacter = *static_cast<const CNetObj_DDNetCharacter *>(Item.m_pData);
				if(const auto *pPrev = static_cast<const CNetObj_DDNetCharacter *>(Sessions.SnapFindItem(SessionId, Conn, ISessions::SNAP_PREV, NETOBJTYPE_DDNETCHARACTER, Item.m_Id)))
				{
					SnapshotClient.m_HasPrevExtendedCharacter = true;
					SnapshotClient.m_PrevExtendedTargetX = pPrev->m_TargetX;
					SnapshotClient.m_PrevExtendedTargetY = pPrev->m_TargetY;
				}
				break;
			case NETOBJTYPE_DDNETPLAYER:
				SnapshotClient.m_HasDDNetPlayer = true;
				SnapshotClient.m_DDNetPlayer = *static_cast<const CNetObj_DDNetPlayer *>(Item.m_pData);
				break;
			case NETOBJTYPE_SPECCHAR:
				SnapshotClient.m_HasSpecChar = true;
				SnapshotClient.m_SpecChar = *static_cast<const CNetObj_SpecChar *>(Item.m_pData);
				break;
			}
		}
	}
	for(CEntitySnapshot &Entity : vEntities)
	{
		if(Entity.m_Type == NETOBJTYPE_GAMEDATA || Entity.m_Type == NETOBJTYPE_FLAG)
			continue;
		const auto Found = std::find_if(vEntityEx.begin(), vEntityEx.end(), [&Entity](const CEntitySnapshot &EntityEx) { return EntityEx.m_Id == Entity.m_Id; });
		if(Found != vEntityEx.end())
		{
			Entity.m_HasEntityEx = true;
			Entity.m_EntityEx = Found->m_EntityEx;
		}
	}
	ApplySnapshotData(Sessions.GameTick(SessionId, Conn), aClients, HasGameInfo ? &GameInfo : nullptr, std::move(vEntities));
	if(HasSpectatorInfo)
		ApplySpectatorInfo(SpectatorInfo);
	if(HasSpectatorCount)
		ApplySpectatorCount(SpectatorCount);
	if(HasDDNetSpectatorInfo)
		ApplyDDNetSpectatorInfo(DDNetSpectatorInfo);
}

void CGameState::ApplySnapshotData(int Tick, std::array<CClientSnapshot, MAX_CLIENTS> aClients, const CNetObj_GameInfo *pGameInfo, std::vector<CEntitySnapshot> vEntities)
{
	m_aClients = aClients;
	for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
	{
		const CClientSnapshot &SnapshotClient = m_aClients[ClientId];
		if(!SnapshotClient.m_HasPlayerInfo)
		{
			m_vClientIdentities[ClientId].Reset();
			m_vClientEmoticons[ClientId].Reset();
		}
		else if(SnapshotClient.m_HasClientInfo)
		{
			m_vClientIdentities[ClientId].m_Active = true;
			m_vClientIdentities[ClientId].m_ClientInfo = SnapshotClient.m_ClientInfo;
		}
	}
	m_vEntities = std::move(vEntities);
	m_HasGameInfo = pGameInfo != nullptr;
	m_GameInfo = pGameInfo ? *pGameInfo : CNetObj_GameInfo{};
	m_HasSpectatorInfo = false;
	m_SpectatorInfo = {};
	m_HasSpectatorCount = false;
	m_SpectatorCount = {};
	m_HasDDNetSpectatorInfo = false;
	m_DDNetSpectatorInfo = {};
	int LocalClientId = -1;
	bool HasUnsetDDNetFinishTimes = false;
	bool HasTrueMillisecondFinishTimes = false;
	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(!m_aClients[ClientId].m_Active)
			m_aProtocol7Clients[ClientId].Reset();
		if(m_aClients[ClientId].m_HasPlayerInfo && m_aClients[ClientId].m_PlayerInfo.m_Local)
			LocalClientId = ClientId;
		if(m_aClients[ClientId].m_HasDDNetPlayer)
		{
			m_Runtime.m_ReceivedDDNetPlayer = true;
			if(m_aClients[ClientId].m_DDNetPlayer.m_FinishTimeSeconds == FinishTime::UNSET)
				HasUnsetDDNetFinishTimes = true;
			// Sub-second precision is only rendered for times under an hour in the scoreboard
			else if(m_aClients[ClientId].m_DDNetPlayer.m_FinishTimeSeconds < 60 * 60 && m_aClients[ClientId].m_DDNetPlayer.m_FinishTimeMillis % 10 != 0)
				HasTrueMillisecondFinishTimes = true;
		}
	}
	m_Runtime.m_ReceivedDDNetPlayerFinishTimes = m_Runtime.m_ReceivedDDNetPlayer && !HasUnsetDDNetFinishTimes;
	m_Runtime.m_ReceivedDDNetPlayerFinishTimesMillis = m_Runtime.m_ReceivedDDNetPlayer && HasTrueMillisecondFinishTimes;
	m_SnapshotTick = Tick;
	m_LocalClientId = LocalClientId;
	RebuildGameWorld();
}

void CGameState::ApplyEmoticon(int ClientId, int Emoticon, int Tick, float StartFraction)
{
	if(!in_range(ClientId, MAX_CLIENTS - 1))
		return;
	CClientEmoticonState &State = m_vClientEmoticons[ClientId];
	State.m_Emoticon = Emoticon;
	State.m_StartTick = Tick;
	State.m_StartFraction = StartFraction;
}

void CGameState::ApplyTuning(const CTuningParams &Tuning, int TuneZone)
{
	m_Runtime.m_CurrentTuning = Tuning;
	if(TuneZone >= 0 && TuneZone < TuneZone::NUM)
		m_aTuning[TuneZone] = Tuning;
	UpdateWorldConfigFromSnapshot();
}

const CNetObj_DDNetCharacter *CGameState::ExtendedCharacter(int ClientId) const
{
	if(ClientId < 0 || ClientId >= MAX_CLIENTS || !m_aClients[ClientId].m_HasExtendedCharacter)
		return nullptr;
	return &m_aClients[ClientId].m_ExtendedCharacter;
}

const CNetObj_GameData *CGameState::GameData() const
{
	const auto It = std::find_if(m_vEntities.begin(), m_vEntities.end(), [](const CEntitySnapshot &Entity) { return Entity.m_Type == NETOBJTYPE_GAMEDATA && Entity.m_vData.size() >= sizeof(CNetObj_GameData); });
	return It == m_vEntities.end() ? nullptr : reinterpret_cast<const CNetObj_GameData *>(It->m_vData.data());
}

void CGameState::SetTeam(int ClientId, int Team)
{
	if(ClientId >= 0 && ClientId < MAX_CLIENTS)
		m_Teams.Team(ClientId, Team);
}

void CGameState::SetCoreGameInfo(const CGameInfo &GameInfo)
{
	m_CoreGameInfo = GameInfo;
	m_Teams.m_NumDDRaceTeams = GameInfo.m_NumDDRaceTeams;
	m_GameWorld.m_WorldConfig.m_IsVanilla = GameInfo.m_PredictVanilla;
	m_GameWorld.m_WorldConfig.m_IsDDRace = GameInfo.m_PredictDDRace;
	m_GameWorld.m_WorldConfig.m_IsFNG = GameInfo.m_PredictFNG;
	m_GameWorld.m_WorldConfig.m_PredictDDRace = GameInfo.m_PredictDDRace;
	m_GameWorld.m_WorldConfig.m_PredictTiles = GameInfo.m_PredictDDRace && GameInfo.m_PredictDDRaceTiles;
	m_GameWorld.m_WorldConfig.m_UseTuneZones = GameInfo.m_PredictDDRaceTiles;
	m_GameWorld.m_WorldConfig.m_BugDDRaceInput = GameInfo.m_BugDDRaceInput;
	m_GameWorld.m_WorldConfig.m_NoWeakHookAndBounce = GameInfo.m_NoWeakHookAndBounce;
	m_GameWorld.m_WorldConfig.m_PredictEvents = GameInfo.m_PredictEvents;
	UpdatePhysicsRules();

	// Doors are map geometry, stamped once like on the server. Whether the
	// server runs the tile physics they belong to is only known from the game
	// info, so this cannot happen at map load.
	if(m_PredictionInitialized && !m_MapDoorsBuilt && m_GameWorld.m_WorldConfig.m_PredictTiles)
	{
		BuildMapDoorCollision(m_GameWorld.Collision());
		m_MapDoorsBuilt = true;
	}
}

void CGameState::UpdateWorldConfigFromSnapshot()
{
	if(m_LocalClientId < 0 || m_LocalClientId >= MAX_CLIENTS || !m_aClients[m_LocalClientId].m_HasCharacter)
		return;
	const CClientSnapshot &LocalClient = m_aClients[m_LocalClientId];
	if(LocalClient.m_Character.m_AmmoCount > 0 && LocalClient.m_Character.m_Weapon != WEAPON_NINJA)
		m_GameWorld.m_WorldConfig.m_InfiniteAmmo = false;
	m_GameWorld.m_WorldConfig.m_IsSolo = !LocalClient.m_HasExtendedCharacter && !m_Runtime.m_CurrentTuning.m_PlayerCollision && !m_Runtime.m_CurrentTuning.m_PlayerHooking;
}

void CGameState::RebuildGameWorld()
{
	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(m_aClients[ClientId].m_HasExtendedCharacter)
			m_Teams.SetSolo(ClientId, (m_aClients[ClientId].m_ExtendedCharacter.m_Flags & CHARACTERFLAG_SOLO) != 0);
	}

	if(!m_PredictionInitialized || m_FullyPredicted)
		return;
	UpdateWorldConfigFromSnapshot();

	m_GameWorld.m_GameTick = m_SnapshotTick;
	m_GameWorld.NetObjBegin(m_Teams, m_LocalClientId);
	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		CClientSnapshot &SnapshotClient = m_aClients[ClientId];
		if(!SnapshotClient.m_HasCharacter)
			continue;
		const int GameTeam = SnapshotClient.m_HasPlayerInfo ? SnapshotClient.m_PlayerInfo.m_Team : ClientId;
		m_GameWorld.NetCharAdd(ClientId, &SnapshotClient.m_Character,
			SnapshotClient.m_HasExtendedCharacter ? &SnapshotClient.m_ExtendedCharacter : nullptr,
			GameTeam, ClientId == m_LocalClientId);
	}
	for(const CEntitySnapshot &Entity : m_vEntities)
		m_GameWorld.NetObjAdd(Entity.m_Id, Entity.m_Type, Entity.m_vData.data(), Entity.m_HasEntityEx ? &Entity.m_EntityEx : nullptr);
	m_GameWorld.NetObjEnd();
}

void CGameState::Predict(const ISessions &Sessions, CSessionId SessionId, int Conn)
{
	PredictTo(Sessions.PredGameTick(SessionId, Conn), [&Sessions, SessionId, Conn](int Tick) {
		return reinterpret_cast<const CNetObj_PlayerInput *>(Sessions.GetInput(SessionId, Conn, Tick));
	});
}

void CGameState::PredictTo(int TargetTick, const std::function<const CNetObj_PlayerInput *(int)> &InputAt)
{
	mem_reset(m_aPredictedClients);
	if(m_FullyPredicted)
		return;
	if(!m_PredictionInitialized || m_LocalClientId < 0 || m_LocalClientId >= MAX_CLIENTS || !m_aClients[m_LocalClientId].m_HasCharacter)
		return;
	if(m_HasGameInfo && (m_GameInfo.m_GameStateFlags & GAMESTATEFLAG_PAUSED))
		return;

	m_PredictedWorld.CopyWorld(&m_GameWorld);
	CCharacter *pLocalCharacter = m_PredictedWorld.GetCharacterById(m_LocalClientId);
	if(!pLocalCharacter)
		return;
	m_PrevPredictedWorld.CopyWorld(&m_PredictedWorld);
	auto RecordPredictionHistory = [this](int Tick) {
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
		{
			if(const CCharacter *pCharacter = m_PredictedWorld.GetCharacterById(ClientId))
			{
				m_vClientPredictionHistory[ClientId].m_aPredPos[Tick % 200] = pCharacter->Core()->m_Pos;
				m_vClientPredictionHistory[ClientId].m_aPredTick[Tick % 200] = Tick;
			}
		}
	};
	RecordPredictionHistory(m_SnapshotTick);

	for(int Tick = m_SnapshotTick + 1; Tick <= TargetTick; Tick++)
	{
		const CNetObj_PlayerInput *pInput = InputAt(Tick);
		if(pInput)
			pLocalCharacter->OnDirectInput(pInput);
		m_PredictedWorld.m_GameTick = Tick;
		if(pInput)
			pLocalCharacter->OnPredictedInput(pInput);
		if(Tick == TargetTick)
			m_PrevPredictedWorld.CopyWorld(&m_PredictedWorld);
		m_PredictedWorld.Tick();
		RecordPredictionHistory(Tick);
	}

	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(CCharacter *pCharacter = m_PrevPredictedWorld.GetCharacterById(ClientId))
		{
			m_aPredictedClients[ClientId].m_HasPrev = true;
			m_aPredictedClients[ClientId].m_Prev = pCharacter->GetCore();
		}
		if(CCharacter *pCharacter = m_PredictedWorld.GetCharacterById(ClientId))
		{
			m_aPredictedClients[ClientId].m_HasCurrent = true;
			m_aPredictedClients[ClientId].m_Current = pCharacter->GetCore();
		}
	}
}

void CGameState::UpdateRenderedClient(int ClientId, bool UsePredicted, bool PredictedLocal, float IntraGameTick, float PredIntraGameTick)
{
	CRenderedClient &RenderedClient = m_vRenderedClients[ClientId];
	RenderedClient = {};
	const CClientSnapshot &SnapshotClient = m_aClients[ClientId];
	if(!SnapshotClient.m_HasCharacter || !SnapshotClient.m_HasPrevCharacter)
		return;

	RenderedClient.m_Active = true;
	RenderedClient.m_Prev = SnapshotClient.m_PrevCharacter;
	RenderedClient.m_Cur = SnapshotClient.m_Character;
	float Intra = IntraGameTick;
	const CPredictedClient &PredictedClient = m_aPredictedClients[ClientId];
	if(UsePredicted && PredictedClient.m_HasPrev && PredictedClient.m_HasCurrent)
	{
		PredictedClient.m_Prev.Write(&RenderedClient.m_Prev);
		PredictedClient.m_Current.Write(&RenderedClient.m_Cur);
		RenderedClient.m_IsPredicted = true;
		RenderedClient.m_IsPredictedLocal = PredictedLocal;
		Intra = PredIntraGameTick;
	}
	RenderedClient.m_Position = mix(
		vec2(RenderedClient.m_Prev.m_X, RenderedClient.m_Prev.m_Y),
		vec2(RenderedClient.m_Cur.m_X, RenderedClient.m_Cur.m_Y),
		Intra);
}

bool CGameState::HasGameWorldCharacter(int ClientId) const
{
	return ClientId >= 0 && ClientId < MAX_CLIENTS && m_GameWorld.GetCharacterById(ClientId) != nullptr;
}

CCharacterCore CGameState::GameWorldCharacterCore(int ClientId) const
{
	const CCharacter *pCharacter = ClientId >= 0 && ClientId < MAX_CLIENTS ? m_GameWorld.GetCharacterById(ClientId) : nullptr;
	return pCharacter ? pCharacter->GetCore() : CCharacterCore{};
}

bool CGameState::IsOtherTeamFromLocalPlayer(int ClientId) const
{
	if(!in_range(ClientId, MAX_CLIENTS - 1) || !in_range(m_LocalClientId, MAX_CLIENTS - 1))
		return false;
	const CNetObj_DDNetCharacter *pLocalExtended = ExtendedCharacter(m_LocalClientId);
	const CNetObj_DDNetCharacter *pClientExtended = ExtendedCharacter(ClientId);
	const bool LocalSolo = pLocalExtended != nullptr && (pLocalExtended->m_Flags & CHARACTERFLAG_SOLO) != 0;
	const bool ClientSolo = pClientExtended != nullptr && (pClientExtended->m_Flags & CHARACTERFLAG_SOLO) != 0;
	if((LocalSolo || ClientSolo) && ClientId != m_LocalClientId)
		return true;
	if(m_Teams.Team(ClientId) == TEAM_SUPER || m_Teams.Team(m_LocalClientId) == TEAM_SUPER)
		return false;
	return m_Teams.Team(ClientId) != m_Teams.Team(m_LocalClientId);
}
