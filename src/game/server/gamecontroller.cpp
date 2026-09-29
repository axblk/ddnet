/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "gamecontroller.h"

#include "entities/character.h"
#include "entities/laser.h"
#include "entities/pickup.h"
#include "entities/projectile.h"
#include "gamecontext.h"
#include "player.h"

#include <base/log.h>
#include <base/net.h>
#include <base/time.h>

#include <engine/antibot.h>
#include <engine/config.h>
#include <engine/map.h>
#include <engine/server.h>
#include <engine/shared/config.h>
#include <engine/shared/protocolglue.h>

#include <generated/protocol.h>
#include <generated/protocol7.h>
#include <generated/server_data.h>

#include <game/mapitems.h>
#include <game/teamscore.h>

#include <algorithm>

// how long the scoreboard of a finished round stays up
static constexpr int ROUND_RESTART_DELAY_SECONDS = 10;

IGameController::IGameController(CGameServices &Services, const CGameModeInfo &GameModeInfo) :
	m_Services(Services),
	m_pGameServer(Services.GameServer()),
	m_pServer(m_pGameServer->Server()),
	m_GameModeInfo(GameModeInfo),
	m_MatchLifecycle(m_pServer->Tick()),
	m_ReadyMode(Services, *this)
{
	str_format(m_aTestingGameType, sizeof(m_aTestingGameType), "Test%s", m_GameModeInfo.m_pGameType);
	m_pGameType = g_Config.m_SvTestingCommands ? m_aTestingGameType : m_GameModeInfo.m_pGameType;
}

CTeamsCore &IGameController::TeamsCore()
{
	return *GameServer()->m_World.Teams();
}

const CTeamsCore &IGameController::TeamsCore() const
{
	return *GameServer()->m_World.Teams();
}

IGameController::~IGameController()
{
	GameServer()->Console()->DeregisterOwner(this);
}

void IGameController::Init(CDbConnectionPool *)
{
	GameServer()->m_World.SetDDNetPhysics(Info().m_DDRace);
	RegisterCommands();
	// the DDRace modes have no ready mode and keep their /pause
	if(!Info().m_DDRace)
		m_ReadyMode.Init();
	InitGameSettings();
	// the DDRace modes play no matches to warm up for
	DoWarmup(Info().m_DDRace ? 0 : g_Config.m_SvWarmup);
	TeamsCore().Reset();
	StartMatchReport();
}

CMatchReport IGameController::MatchReportHeader(CUuid MatchId, int StartTick) const
{
	CMatchReport Header;
	Header.m_MatchId = MatchId;
	Header.m_GameUuid = Services().GameUuid();
	Header.m_ModeId = Info().m_pName;
	Header.m_MapName = Services().Map()->FullName();
	Header.m_MapSha256 = Services().Map()->Sha256();
	Header.m_StartTimeUtc = time_timestamp() - (Server()->Tick() - StartTick) / Server()->TickSpeed();
	Header.m_TickRate = Server()->TickSpeed();
	Header.m_RoundStartTick = StartTick;
	if(IsTeamPlay())
		Header.m_vTeams = {{TEAM_RED, "Red"}, {TEAM_BLUE, "Blue"}};
	return Header;
}

void IGameController::StartMatchReport()
{
	// a race has no rounds to report, only live statistics
	if(Info().m_DDRace || Match().IsWarmup())
		return;
	m_MatchRecorder.Start(MatchReportHeader(RandomUuid(), Match().RoundStartTick()));
	UpdateMatchParticipants();
}

CMatchRecorder::CParticipant *IGameController::MatchParticipant(CPlayer *pPlayer)
{
	CMatchRecorder::CParticipant *pParticipant = m_MatchRecorder.Participant(pPlayer->GetUniqueCid());
	if(!pParticipant && pPlayer->GetTeam() != TEAM_SPECTATORS)
		pParticipant = m_MatchRecorder.Join(pPlayer->GetUniqueCid(), Server()->Tick());
	if(!pParticipant)
		return nullptr;
	const int ClientId = pPlayer->GetCid();
	pParticipant->m_Info.m_DisplayName = Server()->ClientName(ClientId);
	pParticipant->m_Info.m_Clan = Server()->ClientClan(ClientId);
	pParticipant->m_Info.m_Bot = Server()->ClientIsDummy(ClientId);
	if(IsTeamPlay() && pPlayer->GetTeam() != TEAM_SPECTATORS)
		pParticipant->m_Info.m_TeamId = pPlayer->GetTeam();
	m_MatchRecorder.SetPlaying(*pParticipant, pPlayer->GetTeam() != TEAM_SPECTATORS, Server()->Tick());
	return pParticipant;
}

void IGameController::UpdateMatchParticipants()
{
	if(!m_MatchRecorder.IsRunning())
		return;
	for(CPlayer *pPlayer : GameServer()->m_apPlayers)
	{
		if(!pPlayer)
			continue;
		if(CMatchRecorder::CParticipant *pParticipant = MatchParticipant(pPlayer))
			pParticipant->m_Score = SnapPlayerScore(SERVER_DEMO_CLIENT, pPlayer);
	}
	if(IsTeamPlay())
		m_MatchRecorder.SetTeamScores(TeamScore(TEAM_RED), TeamScore(TEAM_BLUE));
}

void IGameController::FinishMatchReport(EMatchTermination Termination, const char *pEndedBy, bool SuddenDeath)
{
	if(!m_MatchRecorder.IsRunning())
		return;
	const CMatchReport Report = m_MatchRecorder.Report(Server()->Tick(), Termination, SuddenDeath);
	// A round nobody played in, such as one on an empty server that stops, has nothing to report.
	if(g_Config.m_SvMatchReportDir[0] != '\0' && !Report.m_vParticipants.empty())
	{
		char aFilename[128];
		if(MatchReportWriteFile(GameServer()->Storage(), g_Config.m_SvMatchReportDir, Report, pEndedBy, g_Config.m_SvName, Server()->Port(), aFilename, sizeof(aFilename)))
			log_info("match", "v=1 ev=report file=%s", aFilename);
	}
	std::string Payload;
	std::string Error;
	if(MatchReportToPacked(Report, Payload, &Error))
	{
		const auto pPayload = std::make_shared<const std::string>(std::move(Payload));
		for(CPlayer *pPlayer : GameServer()->m_apPlayers)
		{
			if(!pPlayer || !Server()->ClientIngame(pPlayer->GetCid()))
				continue;
			if(const CMatchRecorder::CParticipant *pParticipant = m_MatchRecorder.Participant(pPlayer->GetUniqueCid()))
				m_MatchReportSender.Send(Server(), pPlayer->GetCid(), Report, pPayload, false, false, pParticipant->m_Info.m_ParticipantId);
		}
	}
	else
		log_error("game", "failed to build match report: %s", Error.c_str());
	m_MatchRecorder.Stop();
}

void IGameController::AbortMatchReport(EMatchTermination Termination, const char *pEndedBy)
{
	UpdateMatchParticipants();
	FinishMatchReport(Termination, pEndedBy);
}

bool IGameController::BuildLiveStats(int ClientId, CMatchReport &Report, int &LocalParticipantId)
{
	UpdateMatchParticipants();
	const CMatchRecorder::CParticipant *pParticipant = m_MatchRecorder.Participant(GameServer()->m_apPlayers[ClientId]->GetUniqueCid());
	if(!pParticipant)
		return false;
	Report = m_MatchRecorder.Report(Server()->Tick(), EMatchTermination::ABORTED, Match().IsSuddenDeath());
	LocalParticipantId = pParticipant->m_Info.m_ParticipantId;
	return true;
}

void IGameController::SendLiveStats(int ClientId)
{
	if(!GameServer()->m_apPlayers[ClientId] || !m_MatchReportSender.AcceptLiveRequest(ClientId, Server()->Tick(), Server()->TickSpeed()))
		return;
	CMatchReport Report;
	int LocalParticipantId;
	if(!BuildLiveStats(ClientId, Report, LocalParticipantId))
		return;
	std::string Payload;
	std::string Error;
	if(!MatchReportToPacked(Report, Payload, &Error))
	{
		log_error("game", "failed to build live statistics: %s", Error.c_str());
		return;
	}
	// what a race shows is not a match, so it is not kept when the connection breaks
	m_MatchReportSender.Send(Server(), ClientId, Report, std::make_shared<const std::string>(std::move(Payload)), true, !Info().m_DDRace, LocalParticipantId);
}

void IGameController::AddMatchMetric(CPlayer *pPlayer, const char *pMetricId, int64_t Value)
{
	if(CMatchRecorder::CParticipant *pParticipant = MatchParticipant(pPlayer))
		CMatchRecorder::AddExtra(*pParticipant, pMetricId, Value);
}

void IGameController::SetMatchMetric(const char *pMetricId, int64_t Value)
{
	m_MatchRecorder.SetMatchMetric(pMetricId, Value);
}

void IGameController::SetMatchWinners(const std::vector<const CPlayer *> &vpWinners)
{
	std::vector<uint32_t> vWinners;
	vWinners.reserve(vpWinners.size());
	for(const CPlayer *pWinner : vpWinners)
		vWinners.push_back(pWinner->GetUniqueCid());
	m_MatchRecorder.SetWinners(std::move(vWinners));
}

void IGameController::AddMatchDamage(CPlayer *pAttacker, CPlayer *pVictim, int Weapon, int Damage)
{
	if(pAttacker == pVictim || Weapon < 0 || Weapon >= NUM_WEAPONS || Damage <= 0)
		return;
	if(CMatchRecorder::CParticipant *pParticipant = pAttacker ? MatchParticipant(pAttacker) : nullptr)
	{
		CMatchRecorder::AddCombat(*pParticipant, MATCH_COMBAT_HITS, Weapon, 1);
		CMatchRecorder::AddCombat(*pParticipant, MATCH_COMBAT_DAMAGE_DONE, Weapon, Damage);
	}
	if(CMatchRecorder::CParticipant *pParticipant = MatchParticipant(pVictim))
		CMatchRecorder::AddCombat(*pParticipant, MATCH_COMBAT_DAMAGE_TAKEN, Weapon, Damage);
}

void IGameController::OnCharacterFiredWeapon(CCharacter *pCharacter, int Weapon)
{
	if(CMatchRecorder::CParticipant *pParticipant = MatchParticipant(pCharacter->GetPlayer()))
		CMatchRecorder::AddCombat(*pParticipant, MATCH_COMBAT_SHOTS, Weapon, 1);
}

int IGameController::TuningZoneAt(vec2 Position) const
{
	if(!Info().m_DDRace)
		return 0;
	const int MapIndex = GameServer()->Collision()->GetMapIndex(Position);
	return GameServer()->Collision()->IsTune(MapIndex);
}

CPlayer *IGameController::CreatePlayer(uint32_t UniqueClientId, int ClientId, int Team)
{
	return new CPlayer(Services(), UniqueClientId, ClientId, Team);
}

CCharacter *IGameController::CreateCharacter(CPlayer *pPlayer)
{
	const int ClientId = pPlayer->GetCid();
	return new CCharacter(&GameServer()->m_World, GameServer()->GetLastPlayerInput(ClientId));
}

void IGameController::LoadGameSettings()
{
	GameServer()->ConfigManager()->SetGameSettingsReadOnly(false);
	GameServer()->ConfigManager()->SetReadOnly("sv_gametype", true);
	GameServer()->Console()->ExecuteFile(g_Config.m_SvResetFile, IConsole::CLIENT_ID_UNSPECIFIED);
	GameServer()->LoadMapSettings();
	GameServer()->ConfigManager()->SetReadOnly("sv_gametype", false);
	GameServer()->ConfigManager()->SetGameSettingsReadOnly(true);
}

CTuningParams IGameController::DefaultTuning() const
{
	return CTuningParams::DEFAULT;
}

void IGameController::ResetTuningZones()
{
	const CTuningParams Tuning = DefaultTuning();
	for(int i = 0; i < TuneZone::NUM; i++)
	{
		GameServer()->TuningList()[i] = Tuning;
		GameServer()->m_aaZoneEnterMsg[i][0] = 0;
		GameServer()->m_aaZoneLeaveMsg[i][0] = 0;
	}
}

void IGameController::InitGameSettings()
{
	ResetTuningZones();
	if(g_Config.m_SvTuneReset)
		ResetTuning();

	LoadGameSettings();
}

void IGameController::ResetTuning()
{
	*GameServer()->GlobalTuning() = DefaultTuning();
	GameServer()->SendTuningParams(-1);
}

void IGameController::DoActivityCheck()
{
	if(g_Config.m_SvInactiveKickTime == 0)
		return;

	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if(GameServer()->m_apPlayers[i] && GameServer()->m_apPlayers[i]->GetTeam() != TEAM_SPECTATORS && !Server()->IsRconAuthed(i))
		{
			if(Server()->Tick() > GameServer()->m_apPlayers[i]->m_LastActionTick + g_Config.m_SvInactiveKickTime * Server()->TickSpeed() * 60)
			{
				switch(g_Config.m_SvInactiveKick)
				{
				case 0:
				{
					// move player to spectator
					DoTeamChange(GameServer()->m_apPlayers[i], TEAM_SPECTATORS, true);
				}
				break;
				case 1:
				{
					// move player to spectator if the reserved slots aren't filled yet, kick them otherwise
					int Spectators = 0;
					for(auto &pPlayer : GameServer()->m_apPlayers)
						if(pPlayer && pPlayer->GetTeam() == TEAM_SPECTATORS)
							++Spectators;
					if(Spectators >= g_Config.m_SvSpectatorSlots)
						Server()->Kick(i, "Kicked for inactivity");
					else
						DoTeamChange(GameServer()->m_apPlayers[i], TEAM_SPECTATORS, true);
				}
				break;
				case 2:
				{
					// kick the player
					Server()->Kick(i, "Kicked for inactivity");
				}
				}
			}
		}
	}
}

void IGameController::OnPlayerSetTeam(int ClientId, int Team)
{
	if(!IsTeamChangeAllowed())
		return;

	CPlayer *pPlayer = GameServer()->m_apPlayers[ClientId];
	if(pPlayer->GetTeam() == Team)
		return;
	if(g_Config.m_SvSpamprotection && pPlayer->m_LastSetTeam && pPlayer->m_LastSetTeam + Server()->TickSpeed() * g_Config.m_SvTeamChangeDelay > Server()->Tick())
		return;

	if(pPlayer->m_TeamChangeTick > Server()->Tick())
	{
		pPlayer->m_LastSetTeam = Server()->Tick();
		const int TimeLeft = (pPlayer->m_TeamChangeTick - Server()->Tick()) / Server()->TickSpeed();
		char aTime[32];
		str_time((int64_t)TimeLeft * 100, ETimeFormat::HOURS, aTime, sizeof(aTime));
		char aBuf[128];
		str_format(aBuf, sizeof(aBuf), "Time to wait before changing team: %s", aTime);
		GameServer()->SendBroadcast(aBuf, ClientId);
		return;
	}

	char aTeamJoinError[512];
	if(CanJoinTeam(Team, ClientId, aTeamJoinError, sizeof(aTeamJoinError)))
	{
		if(pPlayer->GetTeam() == TEAM_SPECTATORS || Team == TEAM_SPECTATORS)
			GameServer()->m_VoteUpdate = true;
		DoTeamChange(pPlayer, Team, true);
		pPlayer->m_TeamChangeTick = Server()->Tick();
	}
	else
		GameServer()->SendBroadcast(aTeamJoinError, ClientId);
}

void IGameController::OnPlayerKill(int ClientId)
{
	if(IsGamePaused())
		return;

	CPlayer *pPlayer = GameServer()->m_apPlayers[ClientId];
	if(pPlayer->IsPaused() || !pPlayer->GetCharacter())
		return;
	OnPlayerKillKey(pPlayer);
}

void IGameController::OnPlayerKillKey(CPlayer *pPlayer)
{
	SelfKill(pPlayer);
}

void IGameController::SelfKill(CPlayer *pPlayer)
{
	if(pPlayer->m_LastKill && pPlayer->m_LastKill + Server()->TickSpeed() * g_Config.m_SvKillDelay > Server()->Tick())
		return;
	pPlayer->m_LastKill = Server()->Tick();
	pPlayer->KillCharacter(WEAPON_SELF);
	pPlayer->Respawn();
}

void IGameController::OnPlayerCallKickVote(int ClientId, int TargetId, const char *pReason)
{
	if(g_Config.m_SvVoteKickMin)
	{
		int NumPlayers = 0;
		for(int i = 0; i < MAX_CLIENTS; ++i)
		{
			if(!GameServer()->m_apPlayers[i] || GameServer()->m_apPlayers[i]->GetTeam() == TEAM_SPECTATORS)
				continue;

			++NumPlayers;
			for(int j = 0; j < i; ++j)
			{
				if(GameServer()->m_apPlayers[j] && GameServer()->m_apPlayers[j]->GetTeam() != TEAM_SPECTATORS &&
					!net_addr_comp_noport(Server()->ClientAddr(i), Server()->ClientAddr(j)))
				{
					--NumPlayers;
					break;
				}
			}
		}

		if(NumPlayers < g_Config.m_SvVoteKickMin)
		{
			char aMessage[128];
			str_format(aMessage, sizeof(aMessage), "Kick voting requires %d players", g_Config.m_SvVoteKickMin);
			GameServer()->SendChatTarget(ClientId, aMessage);
			return;
		}
	}

	char aChatMessage[512];
	str_format(aChatMessage, sizeof(aChatMessage), "'%s' called for vote to kick '%s' (%s)", Server()->ClientName(ClientId), Server()->ClientName(TargetId), pReason);
	char aSixupDescription[VOTE_DESC_LENGTH];
	str_format(aSixupDescription, sizeof(aSixupDescription), "%2d: %s", TargetId, Server()->ClientName(TargetId));
	char aCommand[VOTE_CMD_LENGTH];
	char aDescription[VOTE_DESC_LENGTH];
	if(!g_Config.m_SvVoteKickBantime)
	{
		str_format(aCommand, sizeof(aCommand), "kick %d Kicked by vote", TargetId);
		str_format(aDescription, sizeof(aDescription), "Kick '%s'", Server()->ClientName(TargetId));
	}
	else
	{
		str_format(aCommand, sizeof(aCommand), "ban %s %d Banned by vote", Server()->ClientAddrString(TargetId, false), g_Config.m_SvVoteKickBantime);
		str_format(aDescription, sizeof(aDescription), "Ban '%s'", Server()->ClientName(TargetId));
	}

	GameServer()->m_apPlayers[ClientId]->m_LastKickVote = time_get();
	GameServer()->m_VoteType = CGameContext::VOTE_TYPE_KICK;
	GameServer()->m_VoteVictim = TargetId;
	GameServer()->CallVote(ClientId, aDescription, aCommand, pReason, aChatMessage, aSixupDescription);
}

void IGameController::OnPlayerCallSpectateVote(int ClientId, int TargetId, const char *pReason)
{
	char aChatMessage[512];
	str_format(aChatMessage, sizeof(aChatMessage), "'%s' called for vote to move '%s' to spectators (%s)", Server()->ClientName(ClientId), Server()->ClientName(TargetId), pReason);
	char aDescription[VOTE_DESC_LENGTH];
	str_format(aDescription, sizeof(aDescription), "Move '%s' to spectators", Server()->ClientName(TargetId));
	char aSixupDescription[VOTE_DESC_LENGTH];
	str_format(aSixupDescription, sizeof(aSixupDescription), "%2d: %s", TargetId, Server()->ClientName(TargetId));
	char aCommand[VOTE_CMD_LENGTH];
	str_format(aCommand, sizeof(aCommand), "set_team %d -1 %d", TargetId, g_Config.m_SvVoteSpectateRejoindelay);

	GameServer()->m_VoteType = CGameContext::VOTE_TYPE_SPECTATE;
	GameServer()->m_VoteVictim = TargetId;
	GameServer()->CallVote(ClientId, aDescription, aCommand, pReason, aChatMessage, aSixupDescription);
}

bool IGameController::CanPlayerVoteOnTargetVote(int, int VoterId) const
{
	return GameServer()->m_apPlayers[VoterId]->GetTeam() != TEAM_SPECTATORS;
}

int IGameController::PlayerVetoActivityStartTick(int ClientId) const
{
	return GameServer()->m_apPlayers[ClientId]->m_JoinTick;
}

int IGameController::PlayerTeamGroup(int ClientId) const
{
	return GameServer()->m_apPlayers[ClientId]->GetTeam();
}

bool IGameController::CanPlayerReceivePreInput(int, int) const
{
	return true;
}

float IGameController::EvaluateSpawnPos(CSpawnEval *pEval, vec2 Pos, int ClientId)
{
	float Score = 0.0f;
	CGameWorld::CEntityIterator Iterator(&GameServer()->m_World, CGameWorld::ENTTYPE_CHARACTER);
	while(CCharacter *pC = static_cast<CCharacter *>(Iterator.Next()))
	{
		if(!pC->CanCollide(ClientId))
			continue;

		const float TeamWeight = pEval->m_FriendlyTeam != -1 && pC->GetPlayer()->GetTeam() == pEval->m_FriendlyTeam ? 0.5f : 1.0f;
		const float d = distance(Pos, pC->m_Pos);
		Score += TeamWeight * (d == 0 ? 1000000000.0f : 1.0f / d);
	}

	return Score;
}

void IGameController::EvaluateSpawnType(CSpawnEval *pEval, ESpawnType SpawnType, int ClientId)
{
	const bool PlayerCollision = GameServer()->GlobalTuning()->m_PlayerCollision;

	bool PlayerCollisionDisabled = false;
	CCharacter *pPlayerCharacter = GameServer()->GetPlayerChar(ClientId);
	if(pPlayerCharacter)
		PlayerCollisionDisabled = pPlayerCharacter->GetCore().m_CollisionDisabled;

	// make sure players keep spawning at the same tile
	// on race maps no matter what
	if(!PlayerCollision && pEval->m_Got)
		return;

	// j == 0: Find an empty slot, j == 1: Take any slot if no empty one found.
	// Only DDRace takes an occupied one, a vanilla tee would be stuck in the other.
	const int NumPasses = Info().m_DDRace ? 2 : 1;
	for(int j = 0; j < NumPasses; j++)
	{
		// get spawn point
		for(const vec2 &SpawnPoint : m_avSpawnPoints[SpawnType])
		{
			vec2 P = SpawnPoint;
			if(j == 0)
			{
				// check if the position is occupado
				CEntity *apEnts[MAX_CLIENTS];
				int Num = GameServer()->m_World.FindEntities(SpawnPoint, 64, apEnts, MAX_CLIENTS, CGameWorld::ENTTYPE_CHARACTER);
				vec2 aPositions[5] = {vec2(0.0f, 0.0f), vec2(-32.0f, 0.0f), vec2(0.0f, -32.0f), vec2(32.0f, 0.0f), vec2(0.0f, 32.0f)}; // start, left, up, right, down
				int Result = -1;
				for(int Index = 0; Index < 5 && Result == -1; ++Index)
				{
					Result = Index;
					if(!PlayerCollision || PlayerCollisionDisabled)
						break;
					for(int c = 0; c < Num; ++c)
					{
						CCharacter *pChr = static_cast<CCharacter *>(apEnts[c]);
						const bool CanCollide = pChr->CanCollide(ClientId) && !pChr->GetCore().m_CollisionDisabled;

						if(GameServer()->Collision()->CheckPoint(SpawnPoint + aPositions[Index]) ||
							(CanCollide && distance(pChr->m_Pos, SpawnPoint + aPositions[Index]) <= pChr->GetProximityRadius()))
						{
							Result = -1;
							break;
						}
					}
				}
				if(Result == -1)
					continue; // try next spawn point

				P += aPositions[Result];
			}

			const float S = pEval->m_RandomSpawn ? random_float() : EvaluateSpawnPos(pEval, P, ClientId);
			if(!pEval->m_Got || (j == 0 && pEval->m_Score > S))
			{
				pEval->m_Got = true;
				pEval->m_Score = S;
				pEval->m_Pos = P;
			}
		}
	}
}

bool IGameController::CanSpawn(int Team, vec2 *pOutPos, int ClientId)
{
	// spectators can't spawn
	if(Team == TEAM_SPECTATORS)
		return false;

	CSpawnEval Eval;
	Eval.m_RandomSpawn = IsSurvival();
	EvaluateSpawnType(&Eval, SPAWNTYPE_DEFAULT, ClientId);
	EvaluateSpawnType(&Eval, SPAWNTYPE_RED, ClientId);
	EvaluateSpawnType(&Eval, SPAWNTYPE_BLUE, ClientId);

	*pOutPos = Eval.m_Pos;
	return Eval.m_Got;
}

bool IGameController::OnEntity(const CMapEntityContext &Context)
{
	const int Index = Context.m_Index;
	dbg_assert(Index >= 0, "Invalid entity index");

	if(Index >= ENTITY_SPAWN && Index <= ENTITY_SPAWN_BLUE)
	{
		if(Context.m_Initial)
			m_avSpawnPoints[Index - ENTITY_SPAWN].emplace_back(Context.m_X * 32.0f + 16.0f, Context.m_Y * 32.0f + 16.0f);
		return true;
	}

	int Type = -1;
	int SubType = 0;

	if(Index == ENTITY_ARMOR_1)
		Type = POWERUP_ARMOR;
	else if(Index == ENTITY_ARMOR_SHOTGUN)
		Type = POWERUP_ARMOR_SHOTGUN;
	else if(Index == ENTITY_ARMOR_GRENADE)
		Type = POWERUP_ARMOR_GRENADE;
	else if(Index == ENTITY_ARMOR_NINJA)
		Type = POWERUP_ARMOR_NINJA;
	else if(Index == ENTITY_ARMOR_LASER)
		Type = POWERUP_ARMOR_LASER;
	else if(Index == ENTITY_HEALTH_1)
		Type = POWERUP_HEALTH;
	else if(Index == ENTITY_WEAPON_SHOTGUN)
	{
		Type = POWERUP_WEAPON;
		SubType = WEAPON_SHOTGUN;
	}
	else if(Index == ENTITY_WEAPON_GRENADE)
	{
		Type = POWERUP_WEAPON;
		SubType = WEAPON_GRENADE;
	}
	else if(Index == ENTITY_WEAPON_LASER)
	{
		Type = POWERUP_WEAPON;
		SubType = WEAPON_LASER;
	}
	else if(Index == ENTITY_POWERUP_NINJA)
	{
		Type = POWERUP_NINJA;
		SubType = WEAPON_NINJA;
	}
	if(Type == -1)
		return false;

	return CreatePickup(Type, SubType, Context);
}

bool IGameController::CreatePickup(int Type, int SubType, const CMapEntityContext &Context)
{
	CPickup *pPickup = new CPickup(&GameServer()->m_World, Type, SubType, Context.m_Layer, Context.m_Number, TileFlagsToPickupFlags(Context.m_Flags));
	pPickup->m_Pos = vec2(Context.m_X * 32.0f + 16.0f, Context.m_Y * 32.0f + 16.0f);
	return true; // NOLINT(clang-analyzer-unix.Malloc)
}

void IGameController::OnPlayerConnect(CPlayer *pPlayer)
{
	int ClientId = pPlayer->GetCid();
	pPlayer->Respawn();

	if(!Server()->ClientPrevIngame(ClientId))
	{
		char aBuf[128];
		str_format(aBuf, sizeof(aBuf), "team_join player='%d:%s' team=%d", ClientId, Server()->ClientName(ClientId), pPlayer->GetTeam());
		GameServer()->Console()->Print(IConsole::OUTPUT_LEVEL_DEBUG, "game", aBuf);
	}
}

void IGameController::OnPlayerDisconnect(class CPlayer *pPlayer, const char *pReason)
{
	m_ReadyMode.OnPlayerLeave(pPlayer->GetCid());
	if(CMatchRecorder::CParticipant *pParticipant = MatchParticipant(pPlayer))
	{
		pParticipant->m_Score = SnapPlayerScore(SERVER_DEMO_CLIENT, pPlayer);
		m_MatchRecorder.SetPlaying(*pParticipant, false, Server()->Tick());
	}
	pPlayer->OnDisconnect();
	int ClientId = pPlayer->GetCid();
	if(Server()->ClientIngame(ClientId))
	{
		char aBuf[512];
		if(!IsSilentPlayer(pPlayer))
		{
			if(pReason && *pReason)
				str_format(aBuf, sizeof(aBuf), "'%s' has left the game (%s)", Server()->ClientName(ClientId), pReason);
			else
				str_format(aBuf, sizeof(aBuf), "'%s' has left the game", Server()->ClientName(ClientId));
			GameServer()->SendChat(-1, TEAM_ALL, aBuf, -1);
		}

		str_format(aBuf, sizeof(aBuf), "leave player='%d:%s'", ClientId, Server()->ClientName(ClientId));
		GameServer()->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "game", aBuf);
	}
}

int IGameController::PlayerAutoRespawnTick(const CPlayer *pPlayer) const
{
	return pPlayer->m_DieTick + 2;
}

IGameModeMapReloadState *IGameController::MapReloadState() const
{
	return GameServer()->GameHost().MapReloadState();
}

void IGameController::DiscardMapReloadState(int ClientId)
{
	GameServer()->GameHost().DiscardMapReloadState(ClientId);
}

void IGameController::RestoreCharacterAfterMapReload(CCharacter *pCharacter)
{
	DiscardMapReloadState(pCharacter->GetPlayer()->GetCid());
}

void IGameController::EndRound()
{
	const bool SuddenDeath = Match().IsSuddenDeath();
	if(!Match().EndRound(Server()->Tick()))
		return;
	UpdateMatchParticipants();
	FinishMatchReport(EMatchTermination::COMPLETED, "round_end", SuddenDeath);

	SetGamePaused(true);
	log_info("game", "end round type='%s'", m_pGameType);
}

void IGameController::ResetGame()
{
	GameServer()->m_World.m_ResetRequested = true;
}

bool IGameController::IsValidTeam(int Team)
{
	return Team == TEAM_SPECTATORS || Team == TEAM_GAME;
}

const char *IGameController::GetTeamName(int Team)
{
	switch(Team)
	{
	case TEAM_SPECTATORS:
		return "spectators";
	case TEAM_GAME:
		return "game";
	default:
		dbg_assert_failed("Invalid Team: %d", Team);
	}
}

void IGameController::SetGamePaused(bool Paused)
{
	// Cannot unpause the game while gameover is active
	if(Match().IsGameOver() && !Paused)
	{
		return;
	}
	GameServer()->m_World.m_Paused = Paused;
}

bool IGameController::IsGamePaused() const
{
	return GameServer()->m_World.m_Paused;
}

bool IGameController::IsPausedWithoutEnd() const
{
	// DoPause pauses without an end unless a mode says otherwise
	return IsGamePaused() && !Match().IsGameOver();
}

void IGameController::StartRound()
{
	// only a round restarted in the middle is still running, its scores are those of the last tick because the mode reset them already
	FinishMatchReport(EMatchTermination::ADMIN_ENDED, "restart");
	ResetGame();

	Match().StartRound(Server()->Tick());
	StartMatchReport();
	SetGamePaused(false);
	Server()->DemoRecorder_HandleAutoStart();
	log_info("game", "start round type='%s' teamplay='%d'", m_pGameType, Info().m_GameFlags & GAMEFLAG_TEAMS);
}

void IGameController::OnPauseCommand(IConsole::IResult *pResult)
{
	if(pResult->NumArguments())
		DoPause(std::clamp(str_toint(pResult->GetString(0)), -1, 1000));
	else
		TogglePause();
}

void IGameController::SetTeamAll(int Team)
{
	// as 0.7 does, a mode without teams puts everybody into the game for the blue team too
	Team = std::clamp(Team, (int)TEAM_SPECTATORS, (int)TEAM_BLUE);
	if(Team != TEAM_SPECTATORS && !IsTeamPlay())
		Team = TEAM_GAME;
	if(!IsValidTeam(Team))
		return;

	Services().SendGameMessage7(protocol7::GAMEMSG_TEAM_ALL, {Team});
	char aBuf[128];
	str_format(aBuf, sizeof(aBuf), "All players were moved to the %s", GetTeamName(Team));
	Services().SendLegacyBroadcast(aBuf);

	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		CPlayer *pPlayer = GameServer()->m_apPlayers[ClientId];
		// only the free slots count, the balance of the teams does not
		if(!pPlayer || !IGameController::CanJoinTeam(Team, ClientId, nullptr, 0))
			continue;
		// being moved is not activity, so it must not postpone the idle kick
		const int LastActionTick = pPlayer->m_LastActionTick;
		DoTeamChange(pPlayer, Team, false);
		pPlayer->m_LastActionTick = LastActionTick;
	}
}

void IGameController::ChangeMap(const char *pToMap)
{
	AbortMatchReport();
	Server()->ChangeMap(pToMap);
}

void IGameController::OnReset()
{
	for(auto &pPlayer : GameServer()->m_apPlayers)
		if(pPlayer)
			pPlayer->Respawn();
}

void IGameController::FinalizeCharacterDeath(const CGameCharacterDeathContext &Context, int ModeSpecial)
{
	Context.m_pVictim->FinalizeDeath(Context.m_Killer, Context.m_Weapon, Context.m_SendKillMessage, ModeSpecial);
	if(Context.m_Weapon == WEAPON_GAME)
		return;
	CPlayer *pVictim = Context.m_pVictim->GetPlayer();
	if(CMatchRecorder::CParticipant *pParticipant = MatchParticipant(pVictim))
	{
		CMatchRecorder::AddCombat(*pParticipant, MATCH_COMBAT_DEATHS, Context.m_Weapon, 1);
		if(Context.m_pKiller == pVictim)
			pParticipant->m_Suicides++;
	}
	if(Context.m_pKiller && Context.m_pKiller != pVictim)
	{
		if(CMatchRecorder::CParticipant *pParticipant = MatchParticipant(Context.m_pKiller))
			CMatchRecorder::AddCombat(*pParticipant, MATCH_COMBAT_KILLS, Context.m_Weapon, 1);
	}
}

void IGameController::OnCharacterDeath(const CGameCharacterDeathContext &Context)
{
	FinalizeCharacterDeath(Context);
}

bool IGameController::OnCharacterTakeDamage(CCharacter *pVictim, const CGameDamageContext &Context)
{
	// the laser and the hammer thaw a frozen tee in DDRace
	if(Context.m_Weapon == WEAPON_LASER || Context.m_Weapon == WEAPON_HAMMER)
		pVictim->Unfreeze();
	if(Context.m_Damage)
		pVictim->SetEmote(EMOTE_PAIN, Server()->Tick() + 500 * Server()->TickSpeed() / 1000);

	pVictim->AddVelocity(Context.m_Force);
	return true;
}

bool IGameController::CanCharacterHitCharacter(CCharacter *, CCharacter *pTarget) const
{
	return pTarget->IsAlive();
}

CWeaponFireResult IGameController::OnCharacterFireWeapon(const CWeaponFireContext &Context)
{
	CCharacter *pCharacter = Context.m_pCharacter;
	if(!pCharacter || Context.m_Weapon < 0 || Context.m_Weapon >= NUM_WEAPONS || !pCharacter->GetWeaponAmmo(Context.m_Weapon))
		return {};

	CWeaponFireResult Result;
	Result.m_Fired = true;
	const int Owner = pCharacter->GetPlayer()->GetCid();

	switch(Context.m_Weapon)
	{
	case WEAPON_HAMMER:
	{
		GameServer()->CreateSound(pCharacter->m_Pos, SOUND_HAMMER_FIRE, pCharacter->TeamMask());
		GameServer()->Antibot()->OnHammerFire(Owner);
		if(pCharacter->HammerHitDisabled())
			break;

		CEntity *apEntities[MAX_CLIENTS];
		const int NumEntities = GameServer()->m_World.FindEntities(
			Context.m_ProjectileStartPosition,
			pCharacter->GetProximityRadius() * 0.5f,
			apEntities,
			MAX_CLIENTS,
			CGameWorld::ENTTYPE_CHARACTER);
		int Hits = 0;
		for(int i = 0; i < NumEntities; i++)
		{
			auto *pTarget = static_cast<CCharacter *>(apEntities[i]);
			if(pTarget == pCharacter || !CanCharacterHitCharacter(pCharacter, pTarget))
				continue;

			if(length(pTarget->m_Pos - Context.m_ProjectileStartPosition) > 0.0f)
				GameServer()->CreateHammerHit(pTarget->m_Pos - normalize(pTarget->m_Pos - Context.m_ProjectileStartPosition) * pCharacter->GetProximityRadius() * 0.5f, pCharacter->TeamMask());
			else
				GameServer()->CreateHammerHit(Context.m_ProjectileStartPosition, pCharacter->TeamMask());

			const vec2 Direction = length(pTarget->m_Pos - pCharacter->m_Pos) > 0.0f ? normalize(pTarget->m_Pos - pCharacter->m_Pos) : vec2(0.0f, -1.0f);
			const vec2 VelocityDelta = pTarget->VelocityDeltaAfterClamping(normalize(Direction + vec2(0.0f, -1.1f)) * 10.0f);
			pTarget->TakeDamage(
				(vec2(0.0f, -1.0f) + VelocityDelta) * Context.m_pTuning->m_HammerStrength,
				g_pData->m_Weapons.m_Hammer.m_pBase->m_Damage,
				Owner,
				Context.m_Weapon);
			GameServer()->Antibot()->OnHammerHit(Owner, pTarget->GetPlayer()->GetCid());
			Hits++;
		}

		if(Hits)
			Result.m_ReloadTicks = Context.m_pTuning->m_HammerHitFireDelay * Server()->TickSpeed() / 1000;
		break;
	}
	case WEAPON_GUN:
		if(!pCharacter->Core()->m_Jetpack || !pCharacter->NinjaJetpack() || pCharacter->HasTelegunGun())
		{
			new CProjectile(
				pCharacter->GameWorld(),
				WEAPON_GUN,
				Owner,
				Context.m_ProjectileStartPosition,
				Context.m_Direction,
				Server()->TickSpeed() * Context.m_pTuning->m_GunLifetime,
				false,
				false,
				-1,
				Context.m_MouseTarget);
			GameServer()->CreateSound(pCharacter->m_Pos, SOUND_GUN_FIRE, pCharacter->TeamMask()); // NOLINT(clang-analyzer-unix.Malloc)
		}
		break;
	case WEAPON_SHOTGUN:
		new CLaser(pCharacter->GameWorld(), pCharacter->m_Pos, Context.m_Direction, Context.m_pTuning->m_LaserReach, Owner, WEAPON_SHOTGUN);
		GameServer()->CreateSound(pCharacter->m_Pos, SOUND_SHOTGUN_FIRE, pCharacter->TeamMask()); // NOLINT(clang-analyzer-unix.Malloc)
		break;
	case WEAPON_GRENADE:
		new CProjectile(
			pCharacter->GameWorld(),
			WEAPON_GRENADE,
			Owner,
			Context.m_ProjectileStartPosition,
			Context.m_Direction,
			Server()->TickSpeed() * Context.m_pTuning->m_GrenadeLifetime,
			false,
			true,
			SOUND_GRENADE_EXPLODE,
			Context.m_MouseTarget);
		GameServer()->CreateSound(pCharacter->m_Pos, SOUND_GRENADE_FIRE, pCharacter->TeamMask()); // NOLINT(clang-analyzer-unix.Malloc)
		break;
	case WEAPON_LASER:
		new CLaser(pCharacter->GameWorld(), pCharacter->m_Pos, Context.m_Direction, Context.m_pTuning->m_LaserReach, Owner, WEAPON_LASER);
		GameServer()->CreateSound(pCharacter->m_Pos, SOUND_LASER_FIRE, pCharacter->TeamMask()); // NOLINT(clang-analyzer-unix.Malloc)
		break;
	case WEAPON_NINJA:
		pCharacter->ActivateNinja(Context.m_Direction);
		GameServer()->CreateSound(pCharacter->m_Pos, SOUND_NINJA_FIRE, pCharacter->TeamMask());
		break;
	default:
		return {};
	}

	return Result;
}

CGamePickupResult IGameController::OnCharacterPickup(CCharacter *, int, int, vec2)
{
	return {};
}

CGameProjectileRules IGameController::ProjectileRules(const CGameProjectileContext &Context) const
{
	return {true, false, 0.001f, Context.m_OwnerConnected ? EProjectileOwnerLossAction::KEEP : EProjectileOwnerLossAction::DETACH, false};
}

void IGameController::OnExplosion(const CGameExplosionContext &Context)
{
	GameServer()->CreateExplosionEvent(Context.m_Position, Context.m_Mask);
	if(Context.m_NoDamage)
		return;

	CEntity *apEntities[MAX_CLIENTS];
	constexpr float Radius = 135.0f;
	constexpr float InnerRadius = 48.0f;
	const int Num = GameServer()->m_World.FindEntities(Context.m_Position, Radius, apEntities, MAX_CLIENTS, CGameWorld::ENTTYPE_CHARACTER);
	for(int i = 0; i < Num; i++)
	{
		auto *pCharacter = static_cast<CCharacter *>(apEntities[i]);
		if(!Context.m_AffectMask.test(pCharacter->GetPlayer()->GetCid()))
			continue;
		const vec2 Difference = pCharacter->m_Pos - Context.m_Position;
		const float Distance = length(Difference);
		const vec2 ForceDirection = Distance > 0.0f ? normalize(Difference) : vec2(0.0f, 1.0f);
		const float Falloff = 1.0f - std::clamp((Distance - InnerRadius) / (Radius - InnerRadius), 0.0f, 1.0f);
		const float Damage = GameServer()->GlobalTuning()->m_ExplosionStrength * Falloff;
		if((int)Damage == 0)
			continue;
		pCharacter->TakeDamage(ForceDirection * Damage * 2.0f, (int)Damage, Context.m_Owner, Context.m_Weapon, true, Context.m_AttackerTeam);
	}
}

void IGameController::OnCharacterSpawn(class CCharacter *pChr)
{
	// default health
	pChr->IncreaseHealth(10);

	// give default weapons
	pChr->GiveWeapon(WEAPON_HAMMER);
	pChr->GiveWeapon(WEAPON_GUN);
}

void IGameController::TickCharacterPostCore(CCharacter *pCharacter)
{
	if(pCharacter->GameLayerClipped(pCharacter->m_Pos) || pCharacter->IsOnDeathTile())
		pCharacter->Die(pCharacter->GetPlayer()->GetCid(), WEAPON_WORLD);
}

void IGameController::DoWarmup(int Seconds)
{
	// as in 0.7, a warmup without an end waits for everybody to be ready, which without ready mode is right away
	if(Seconds < 0)
		Match().WaitForReady();
	else
		Match().SetWarmupTicks(Seconds * Server()->TickSpeed());
}

void IGameController::SendGameInfoSixup(int ClientId)
{
	protocol7::CNetMsg_Sv_GameInfo Msg;
	Msg.m_GameFlags = Info().m_GameFlags;
	Msg.m_MatchCurrent = Match().RoundCount() + 1;
	Msg.m_MatchNum = 0;
	Msg.m_ScoreLimit = ScoreLimit();
	Msg.m_TimeLimit = TimeLimit();
	Server()->SendPackMsg(&Msg, MSGFLAG_VITAL | MSGFLAG_NORECORD, ClientId);
}

void IGameController::Tick()
{
	UpdateMatchParticipants();
	m_MatchReportSender.Tick(Server());

	// 0.7 clients only learn the limits and the round from the game info message
	if(ScoreLimit() != m_SixupScoreLimit || TimeLimit() != m_SixupTimeLimit || Match().RoundCount() != m_SixupRoundCount)
	{
		m_SixupScoreLimit = ScoreLimit();
		m_SixupTimeLimit = TimeLimit();
		m_SixupRoundCount = Match().RoundCount();
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
		{
			if(Server()->ClientIngame(ClientId) && Server()->IsSixup(ClientId))
				SendGameInfoSixup(ClientId);
		}
	}

	m_ReadyMode.Tick();
	if(Match().TickWarmup())
		StartRound();

	if(Match().ShouldRestartRound(Server()->Tick(), ROUND_RESTART_DELAY_SECONDS * Server()->TickSpeed()))
	{
		StartRound();
		Match().AdvanceRound();
	}

	DoActivityCheck();
}

void IGameController::Snap(int SnappingClient)
{
	CNetObj_GameInfo GameInfo = {};

	GameInfo.m_GameFlags = GameFlags_ClampToSix(Info().m_GameFlags);
	GameInfo.m_GameStateFlags = 0;
	if(Match().IsGameOver())
		GameInfo.m_GameStateFlags |= GAMESTATEFLAG_GAMEOVER;
	if(Match().IsSuddenDeath())
		GameInfo.m_GameStateFlags |= GAMESTATEFLAG_SUDDENDEATH;
	if(IsGamePaused())
		GameInfo.m_GameStateFlags |= GAMESTATEFLAG_PAUSED;
	GameInfo.m_RoundStartTick = Match().RoundStartTick();
	GameInfo.m_WarmupTimer = Match().WarmupTicks();
	GameInfo.m_ScoreLimit = ScoreLimit();
	GameInfo.m_TimeLimit = TimeLimit();

	GameInfo.m_RoundNum = 0;
	GameInfo.m_RoundCurrent = Match().RoundCount() + 1;
	UpdateGameInfo(GameInfo, SnappingClient);
	Server()->SnapNewItem(0, GameInfo);

	CNetObj_GameInfoEx GameInfoEx = {};
	GameInfoEx.m_Flags = GameInfoFlags(SnappingClient);
	GameInfoEx.m_Flags2 = GameInfoFlags2(SnappingClient);
	GameInfoEx.m_Version = GAMEINFO_CURVERSION;
	GameInfoEx.m_MinTeamSize = g_Config.m_SvMinTeamSize;
	GameInfoEx.m_MaxTeamSize = g_Config.m_SvMaxTeamSize;
	GameInfoEx.m_NumDDRaceTeams = NUM_DDRACE_TEAMS;
	Server()->SnapNewItem(0, GameInfoEx);

	if(Server()->IsSixup(SnappingClient))
	{
		protocol7::CNetObj_GameData GameData = {};
		GameData.m_GameStartTick = Match().RoundStartTick();
		GameData.m_GameStateFlags = 0;
		if(Match().IsGameOver())
			GameData.m_GameStateFlags |= protocol7::GAMESTATEFLAG_GAMEOVER;
		if(Match().IsSuddenDeath())
			GameData.m_GameStateFlags |= protocol7::GAMESTATEFLAG_SUDDENDEATH;
		// A game over pauses the world, but a 0.7 client would show a paused
		// game on top of the scores
		if(IsGamePaused() && !(GameData.m_GameStateFlags & protocol7::GAMESTATEFLAG_GAMEOVER))
			GameData.m_GameStateFlags |= protocol7::GAMESTATEFLAG_PAUSED;
		// A 0.7 client counts warmup down to the end tick and shows it after
		// a match as the time the match took, which is what a 0.7 server
		// sends. A running match needs none, the start tick is enough.
		if(Match().IsGameOver())
		{
			GameData.m_GameStateEndTick = Match().GameOverTick() - Match().RoundStartTick();
		}
		else if(Match().IsWarmup())
		{
			// a warmup that waits for players has no end to count down to
			GameData.m_GameStateFlags |= protocol7::GAMESTATEFLAG_WARMUP;
			GameData.m_GameStateEndTick = Match().IsWarmupWithoutEnd() ? 0 : Server()->Tick() + Match().WarmupTicks();
		}
		UpdateGameDataSixup(GameData, SnappingClient);
		Server()->SnapNewItem(0, GameData);
	}

	m_ReadyMode.Snap(SnappingClient);
	SnapMode(SnappingClient);
}

bool IGameController::IsSurvival() const
{
	return Info().m_GameFlags & protocol7::GAMEFLAG_SURVIVAL;
}

int IGameController::GetAutoTeam(int NotThisId)
{
	int Team = TEAM_GAME;

	if(CanJoinTeam(Team, NotThisId, nullptr, 0))
		return Team;
	return TEAM_SPECTATORS;
}

bool IGameController::CanJoinTeam(int Team, int NotThisId, char *pErrorReason, int ErrorReasonSize)
{
	const CPlayer *pPlayer = GameServer()->m_apPlayers[NotThisId];
	if(pPlayer && pPlayer->IsPaused())
	{
		if(pErrorReason)
			str_copy(pErrorReason, "Use /pause first then you can kill", ErrorReasonSize);
		return false;
	}
	if(Team == TEAM_SPECTATORS || (pPlayer && pPlayer->GetTeam() != TEAM_SPECTATORS))
		return true;

	int aNumplayers[2] = {0, 0};
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(GameServer()->m_apPlayers[i] && i != NotThisId)
		{
			if(GameServer()->m_apPlayers[i]->GetTeam() >= TEAM_RED && GameServer()->m_apPlayers[i]->GetTeam() <= TEAM_BLUE)
				aNumplayers[GameServer()->m_apPlayers[i]->GetTeam()]++;
		}
	}

	if((aNumplayers[0] + aNumplayers[1]) < PlayerSlots())
		return true;

	if(pErrorReason)
		str_format(pErrorReason, ErrorReasonSize, "Only %d active players are allowed", PlayerSlots());
	return false;
}

int IGameController::PlayerSlots() const
{
	return std::max(0, std::min(g_Config.m_SvPlayerSlots, Server()->MaxClients() - g_Config.m_SvSpectatorSlots));
}

CClientMask IGameController::GetMaskForPlayerWorldEvent(int, int ExceptId)
{
	CClientMask Mask = CClientMask().set();
	if(ExceptId != -1)
		Mask.reset(ExceptId);
	return Mask;
}

void IGameController::DoTeamChange(CPlayer *pPlayer, int Team, bool DoChatMsg)
{
	if(!IsValidTeam(Team))
		return;

	if(Team == pPlayer->GetTeam())
		return;

	pPlayer->SetTeam(Team);
	MatchParticipant(pPlayer);
	int ClientId = pPlayer->GetCid();

	char aBuf[128];
	if(DoChatMsg)
	{
		str_format(aBuf, sizeof(aBuf), "'%s' joined the %s", Server()->ClientName(ClientId), GetTeamName(Team));
		GameServer()->SendChat(-1, TEAM_ALL, aBuf);
	}

	str_format(aBuf, sizeof(aBuf), "team_join player='%d:%s' m_Team=%d", ClientId, Server()->ClientName(ClientId), Team);
	GameServer()->Console()->Print(IConsole::OUTPUT_LEVEL_DEBUG, "game", aBuf);

	// OnPlayerInfoChange(pPlayer);
}

int IGameController::TileFlagsToPickupFlags(int TileFlags) const
{
	int PickupFlags = 0;
	if(TileFlags & TILEFLAG_XFLIP)
		PickupFlags |= PICKUPFLAG_XFLIP;
	if(TileFlags & TILEFLAG_YFLIP)
		PickupFlags |= PICKUPFLAG_YFLIP;
	if(TileFlags & TILEFLAG_ROTATE)
		PickupFlags |= PICKUPFLAG_ROTATE;
	return PickupFlags;
}

bool IGameController::IsReadyParticipant(int ClientId) const
{
	// who is still connecting is waited for once in the game
	const CPlayer *pPlayer = GameServer()->m_apPlayers[ClientId];
	return pPlayer && Server()->ClientIngame(ClientId) && pPlayer->GetTeam() != TEAM_SPECTATORS && !IsPlayerDeadSpectator(ClientId);
}

void IGameController::StartMatch()
{
	Match().SetWarmupTicks(0);
	StartRound();
}
