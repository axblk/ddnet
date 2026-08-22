/* (c) Shereef Marzouk. See "licence DDRace.txt" and the readme.txt in the root of the distribution for more information. */
#include "teams.h"

#include "gamecontroller.h"
#include "player.h"
#include "playermapping.h"
#include "score.h"
#include "teehistorian.h"

#include <base/dbg.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/server.h>
#include <engine/shared/config.h>
#include <engine/shared/protocol.h>

#include <game/collision.h>
#include <game/mapitems.h>
#include <game/server/entities/character.h>
#include <game/server/gamemodes/ddrace_character.h>
#include <game/server/interactions.h>
#include <game/team_state.h>

#include <bitset>

CGameTeams::CGameTeams(CGameServices &Services, CTeamsCore &TeamsCore, const IGameController &Controller) :
	m_Services(Services),
	m_Controller(Controller),
	m_Core(TeamsCore)
{
}

CScore &CGameTeams::Score() const
{
	dbg_assert(m_pScore, "DDRace teams require an initialized score service");
	return *m_pScore;
}

bool CGameTeams::PracticeByDefault() const
{
	return g_Config.m_SvPracticeByDefault && g_Config.m_SvTestingCommands;
}

void CGameTeams::SendSaveCode(int Team, int TeamSize, int State, const char *pError, const char *pSaveRequester, const char *pServerName, const char *pGeneratedCode, const char *pCode)
{
	char aBuf[512];

	CMsgPacker Msg(NETMSGTYPE_SV_SAVECODE);
	Msg.AddInt(State);
	Msg.AddString(pError);
	Msg.AddString(pSaveRequester);
	Msg.AddString(pServerName);
	Msg.AddString(pGeneratedCode);
	Msg.AddString(pCode);
	char aTeamMembers[1024];
	aTeamMembers[0] = '\0';
	int NumMembersSent = 0;
	for(int MemberId = 0; MemberId < MAX_CLIENTS; MemberId++)
	{
		if(!Services().Player(MemberId))
			continue;
		if(m_Core.Team(MemberId) != Team)
			continue;
		if(NumMembersSent++ > 10)
		{
			str_format(aBuf, sizeof(aBuf), " and %d others", (TeamSize - NumMembersSent) + 1);
			str_append(aTeamMembers, aBuf);
			break;
		}

		if(NumMembersSent > 1)
			str_append(aTeamMembers, ", ");
		str_append(aTeamMembers, Server()->ClientName(MemberId));
	}
	Msg.AddString(aTeamMembers);

	for(int MemberId = 0; MemberId < MAX_CLIENTS; MemberId++)
	{
		if(!Services().Player(MemberId))
			continue;
		if(m_Core.Team(MemberId) != Team)
			continue;

		if(Services().ClientVersion(MemberId) >= VERSION_DDNET_SAVE_CODE)
		{
			Server()->SendMsg(&Msg, MSGFLAG_VITAL, MemberId);
		}
		else
		{
			switch(State)
			{
			case SAVESTATE_PENDING:
				if(pCode[0] == '\0')
				{
					str_format(aBuf,
						sizeof(aBuf),
						"Team save in progress. You'll be able to load with '/load %s'",
						pGeneratedCode);
				}
				else
				{
					str_format(aBuf,
						sizeof(aBuf),
						"Team save in progress. You'll be able to load with '/load %s' if save is successful or with '/load %s' if it fails",
						pCode,
						pGeneratedCode);
				}
				break;
			case SAVESTATE_DONE:
				if(str_comp(pServerName, g_Config.m_SvSqlServerName) == 0)
				{
					str_format(aBuf, sizeof(aBuf),
						"Team successfully saved by %s. Use '/load %s' to continue",
						pSaveRequester, pCode[0] ? pCode : pGeneratedCode);
				}
				else
				{
					str_format(aBuf, sizeof(aBuf),
						"Team successfully saved by %s. Use '/load %s' on %s to continue",
						pSaveRequester, pCode[0] ? pCode : pGeneratedCode, pServerName);
				}
				break;
			case SAVESTATE_FALLBACKFILE:
				Services().SendBroadcast("Database connection failed, teamsave written to a file instead. On official DDNet servers this will automatically be inserted into the database every full hour.", MemberId);
				if(str_comp(pServerName, g_Config.m_SvSqlServerName) == 0)
				{
					str_format(aBuf, sizeof(aBuf),
						"Team successfully saved by %s. The database connection failed, using generated save code instead to avoid collisions. Use '/load %s' to continue",
						pSaveRequester, pCode[0] ? pCode : pGeneratedCode);
				}
				else
				{
					str_format(aBuf, sizeof(aBuf),
						"Team successfully saved by %s. The database connection failed, using generated save code instead to avoid collisions. Use '/load %s' on %s to continue",
						pSaveRequester, pCode[0] ? pCode : pGeneratedCode, pServerName);
				}
				break;
			case SAVESTATE_ERROR:
			case SAVESTATE_WARNING:
				str_copy(aBuf, pError);
				break;
			default:
				dbg_assert_failed("Unexpected save state %d", State);
			}
			Services().SendChatTarget(MemberId, aBuf);
		}
	}
}

void CGameTeams::Reset()
{
	m_Core.Reset(g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO);
	UpdateLegacyTeamMap();
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		// only the run restarts, the rescue mode and the tees for /back and /lastdeath stay
		m_aPlayerState[i].m_TeeStarted = false;
		m_aPlayerState[i].m_TeeFinished = false;
		m_aPlayerState[i].m_LastChat = 0;
		SendTeamsState(i);
	}

	for(int i = 0; i < NUM_DDRACE_TEAMS; ++i)
	{
		m_aTeamState[i] = ETeamState::EMPTY;
		m_aTeamLocked[i] = false;
		m_aTeamFlock[i] = false;
		m_apSaveTeamResult[i] = nullptr;
		m_aTeamSentStartWarning[i] = false;
		if(PracticeByDefault())
			m_aPractice[i] = true;
		ResetRoundState(i);
	}
}

void CGameTeams::ResetPlayer(int ClientId)
{
	m_aPlayerState[ClientId] = CPlayerState{};
}

void CGameTeams::SaveLastTeleport(CCharacterDDRace *pCharacter)
{
	auto &LastTeleTee = m_aPlayerState[pCharacter->GetPlayer()->GetCid()].m_LastTeleTee;
	LastTeleTee.emplace();
	LastTeleTee->Save(pCharacter);
}

bool CGameTeams::LoadLastTeleport(CCharacterDDRace *pCharacter)
{
	auto &LastTeleTee = m_aPlayerState[pCharacter->GetPlayer()->GetCid()].m_LastTeleTee;
	if(!LastTeleTee.has_value())
		return false;
	LastTeleTee->Load(pCharacter);
	return true;
}

void CGameTeams::ResetRoundState(int Team)
{
	ResetInvited(Team);
	if(Team != TEAM_SUPER)
		ResetSwitchers(Team);

	if(!PracticeByDefault())
		m_aPractice[Team] = false;
	m_aTeamUnfinishableKillTick[Team] = -1;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(m_Core.Team(i) == Team && Services().Player(i))
		{
			m_aPlayerState[i].m_VotedForPractice = false;
			m_aPlayerState[i].m_SwapTargetClientId = -1;
			m_aPlayerState[i].m_LastSwap = 0;
		}
	}
}

void CGameTeams::ResetSwitchers(int Team) // NOLINT(readability-make-member-function-const)
{
	for(auto &Switcher : Services().Switchers())
	{
		Switcher.m_aStatus[Team] = Switcher.m_Initial;
		Switcher.m_aEndTick[Team] = 0;
		Switcher.m_aType[Team] = TILE_SWITCHOPEN;
	}
}

void CGameTeams::OnCharacterStart(int ClientId)
{
	int Tick = Server()->Tick();
	CCharacterDDRace *pStartingChar = Character(ClientId);
	if(!pStartingChar)
		return;
	if(g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO && pStartingChar->m_DDRaceState == ERaceState::STARTED)
		return;
	if((g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO || (m_Core.Team(ClientId) != TEAM_FLOCK && !m_aTeamFlock[m_Core.Team(ClientId)])) && pStartingChar->m_DDRaceState == ERaceState::FINISHED)
		return;
	if(g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO &&
		(m_Core.Team(ClientId) == TEAM_FLOCK || TeamFlock(m_Core.Team(ClientId)) || m_Core.Team(ClientId) == TEAM_SUPER))
	{
		if(TeamFlock(m_Core.Team(ClientId)) && (m_aTeamState[m_Core.Team(ClientId)] < ETeamState::STARTED))
			ChangeTeamState(m_Core.Team(ClientId), ETeamState::STARTED);

		m_aPlayerState[ClientId].m_TeeStarted = true;
		pStartingChar->m_DDRaceState = ERaceState::STARTED;
		pStartingChar->m_StartTime = Tick;
		return;
	}
	bool Waiting = false;
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if(m_Core.Team(ClientId) != m_Core.Team(i))
			continue;
		CPlayer *pPlayer = GetPlayer(i);
		if(!pPlayer || !pPlayer->IsPlaying())
			continue;
		if(GetDDRaceState(pPlayer) != ERaceState::FINISHED)
			continue;

		Waiting = true;
		pStartingChar->m_DDRaceState = ERaceState::NONE;

		if(m_aPlayerState[ClientId].m_LastChat + Server()->TickSpeed() + g_Config.m_SvChatDelay < Tick)
		{
			char aBuf[128];
			str_format(
				aBuf,
				sizeof(aBuf),
				"%s has finished and didn't go through start yet, wait for them or join another team.",
				Server()->ClientName(i));
			Services().SendChatTarget(ClientId, aBuf);
			m_aPlayerState[ClientId].m_LastChat = Tick;
		}
		if(m_aPlayerState[i].m_LastChat + Server()->TickSpeed() + g_Config.m_SvChatDelay < Tick)
		{
			char aBuf[128];
			str_format(
				aBuf,
				sizeof(aBuf),
				"%s wants to start a new round, kill or walk to start.",
				Server()->ClientName(ClientId));
			Services().SendChatTarget(i, aBuf);
			m_aPlayerState[i].m_LastChat = Tick;
		}
	}

	if(!Waiting)
	{
		m_aPlayerState[ClientId].m_TeeStarted = true;
	}

	if(m_aTeamState[m_Core.Team(ClientId)] < ETeamState::STARTED && !Waiting)
	{
		ChangeTeamState(m_Core.Team(ClientId), ETeamState::STARTED);
		m_aTeamSentStartWarning[m_Core.Team(ClientId)] = false;
		m_aTeamUnfinishableKillTick[m_Core.Team(ClientId)] = -1;

		int NumPlayers = TeamSize(m_Core.Team(ClientId));

		char aBuf[512];
		str_format(
			aBuf,
			sizeof(aBuf),
			"Team %d started with %d player%s: ",
			m_Core.Team(ClientId),
			NumPlayers,
			NumPlayers == 1 ? "" : "s");

		bool First = true;

		for(int i = 0; i < MAX_CLIENTS; ++i)
		{
			if(m_Core.Team(ClientId) == m_Core.Team(i))
			{
				CPlayer *pPlayer = GetPlayer(i);
				// TODO: THE PROBLEM IS THAT THERE IS NO CHARACTER SO START TIME CAN'T BE SET!
				if(pPlayer && (pPlayer->IsPlaying() || TeamLocked(m_Core.Team(ClientId))))
				{
					SetDDRaceState(pPlayer, ERaceState::STARTED);
					SetStartTime(pPlayer, Tick);

					if(First)
						First = false;
					else
						str_append(aBuf, ", ");

					str_append(aBuf, Services().Server()->ClientName(i));
				}
			}
		}

		if(g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO && g_Config.m_SvMaxTeamSize != 2 && g_Config.m_SvPauseable)
		{
			for(int i = 0; i < MAX_CLIENTS; ++i)
			{
				CPlayer *pPlayer = GetPlayer(i);
				if(m_Core.Team(ClientId) == m_Core.Team(i) && pPlayer && (pPlayer->IsPlaying() || TeamLocked(m_Core.Team(ClientId))))
				{
					Services().SendChatTarget(i, aBuf);
				}
			}
		}
	}
}

void CGameTeams::OnCharacterFinish(int ClientId)
{
	if(((m_Core.Team(ClientId) == TEAM_FLOCK || m_aTeamFlock[m_Core.Team(ClientId)]) && g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO) || m_Core.Team(ClientId) == TEAM_SUPER)
	{
		CPlayer *pPlayer = GetPlayer(ClientId);
		if(pPlayer && pPlayer->IsPlaying())
		{
			int TimeTicks = Server()->Tick() - GetStartTime(pPlayer);
			if(TimeTicks <= 0)
				return;
			char aTimestamp[TIMESTAMP_STR_LENGTH];
			str_timestamp_format(aTimestamp, sizeof(aTimestamp), TimestampFormat::SPACE); // 2019-04-02 19:41:58

			OnFinish(pPlayer, TimeTicks, aTimestamp);
		}
	}
	else
	{
		if(m_aPlayerState[ClientId].m_TeeStarted)
		{
			m_aPlayerState[ClientId].m_TeeFinished = true;
		}
		CheckTeamFinished(m_Core.Team(ClientId));
	}
}

void CGameTeams::Tick()
{
	int Now = Server()->Tick();
	for(auto &Switcher : Services().Switchers())
	{
		for(int Team = 0; Team < NUM_DDRACE_TEAMS; ++Team)
		{
			if(Switcher.m_aEndTick[Team] <= Now && Switcher.m_aType[Team] == TILE_SWITCHTIMEDOPEN)
			{
				Switcher.m_aStatus[Team] = false;
				Switcher.m_aEndTick[Team] = 0;
				Switcher.m_aType[Team] = TILE_SWITCHCLOSE;
			}
			else if(Switcher.m_aEndTick[Team] <= Now && Switcher.m_aType[Team] == TILE_SWITCHTIMEDCLOSE)
			{
				Switcher.m_aStatus[Team] = true;
				Switcher.m_aEndTick[Team] = 0;
				Switcher.m_aType[Team] = TILE_SWITCHOPEN;
			}
		}
	}

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CPlayerData *pData = Score().PlayerData(i);
		if(!Server()->IsRecording(i))
			continue;

		if(Now >= pData->m_RecordStopTick && pData->m_RecordStopTick != -1)
		{
			Server()->SaveDemo(i, pData->m_RecordFinishTime);
			pData->m_RecordStopTick = -1;
		}
	}

	for(int i = 0; i < TEAM_SUPER; i++)
	{
		if(m_aTeamUnfinishableKillTick[i] == -1 || m_aTeamState[i] != ETeamState::STARTED_UNFINISHABLE)
		{
			continue;
		}
		if(Now >= m_aTeamUnfinishableKillTick[i])
		{
			if(m_aPractice[i])
			{
				m_aTeamUnfinishableKillTick[i] = -1;
				continue;
			}
			Services().SendChatTeam(i, "Your team was killed because it couldn't finish anymore and hasn't entered /practice mode");
			KillTeam(i, -1);
		}
	}

	int Frequency = Server()->TickSpeed() * 60;
	int Remainder = Server()->TickSpeed() * 30;
	std::bitset<NUM_DDRACE_TEAMS> TeamHasWantedStartTime;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CCharacterDDRace *pChar = Character(i);
		int Team = m_Core.Team(i);
		if(!pChar || m_aTeamState[Team] != ETeamState::STARTED || m_aTeamFlock[Team] || m_aPlayerState[i].m_TeeStarted || m_aPractice[m_Core.Team(i)])
		{
			continue;
		}
		if((Now - pChar->m_StartTime) % Frequency == Remainder)
		{
			TeamHasWantedStartTime.set(m_Core.Team(i));
		}
	}
	TeamHasWantedStartTime.reset(TEAM_FLOCK);
	if(TeamHasWantedStartTime.none())
	{
		return;
	}
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!TeamHasWantedStartTime.test(i))
		{
			continue;
		}
		if(TeamSize(i) <= 1)
		{
			continue;
		}
		bool TeamHasCheatCharacter = false;
		int NumPlayersNotStarted = 0;
		char aPlayerNames[256];
		aPlayerNames[0] = 0;
		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			if(Character(j) && Character(j)->m_DDRaceState == ERaceState::CHEATED)
				TeamHasCheatCharacter = true;
			if(m_Core.Team(j) == i && !m_aPlayerState[j].m_TeeStarted)
			{
				if(aPlayerNames[0])
				{
					str_append(aPlayerNames, ", ");
				}
				str_append(aPlayerNames, Server()->ClientName(j));
				NumPlayersNotStarted += 1;
			}
		}
		if(!aPlayerNames[0] || TeamHasCheatCharacter)
		{
			continue;
		}
		char aBuf[512];
		str_format(aBuf, sizeof(aBuf),
			"Your team has %d %s not started yet, they need "
			"to touch the start before this team can finish: %s",
			NumPlayersNotStarted,
			NumPlayersNotStarted == 1 ? "player that has" : "players that have",
			aPlayerNames);
		Services().SendChatTeam(i, aBuf);
	}
}

void CGameTeams::CheckTeamFinished(int Team)
{
	if(TeamFinished(Team))
	{
		CPlayer *apTeamPlayers[MAX_CLIENTS];
		unsigned int PlayersCount = 0;

		for(int i = 0; i < MAX_CLIENTS; ++i)
		{
			if(Team == m_Core.Team(i))
			{
				CPlayer *pPlayer = GetPlayer(i);
				if(pPlayer && pPlayer->IsPlaying())
				{
					m_aPlayerState[i].m_TeeStarted = false;
					m_aPlayerState[i].m_TeeFinished = false;

					apTeamPlayers[PlayersCount++] = pPlayer;
				}
			}
		}

		if(PlayersCount > 0)
		{
			int TimeTicks = Server()->Tick() - GetStartTime(apTeamPlayers[0]);
			float Time = (float)TimeTicks / (float)Server()->TickSpeed();
			if(TimeTicks <= 0)
			{
				return;
			}

			if(m_aPractice[Team])
			{
				ChangeTeamState(Team, ETeamState::FINISHED);

				const int Minutes = (int)Time / 60;
				const float Seconds = Time - (Minutes * 60.0f);

				char aBuf[256];
				str_format(aBuf, sizeof(aBuf),
					"Your team would've finished in: %d minute(s) %5.2f second(s). Since you had practice mode enabled your rank doesn't count.",
					Minutes, Seconds);
				Services().SendChatTeam(Team, aBuf);

				for(unsigned int i = 0; i < PlayersCount; ++i)
				{
					SetDDRaceState(apTeamPlayers[i], ERaceState::FINISHED);
				}

				return;
			}

			char aTimestamp[TIMESTAMP_STR_LENGTH];
			str_timestamp_format(aTimestamp, sizeof(aTimestamp), TimestampFormat::SPACE); // 2019-04-02 19:41:58

			for(unsigned int i = 0; i < PlayersCount; ++i)
				OnFinish(apTeamPlayers[i], TimeTicks, aTimestamp);
			ChangeTeamState(Team, ETeamState::FINISHED); // TODO: Make it better
			OnTeamFinish(Team, apTeamPlayers, PlayersCount, TimeTicks, aTimestamp);
		}
	}
}

bool CGameTeams::CanJoinTeam(int ClientId, int Team, char *pError, int ErrorSize) const
{
	int CurrentTeam = m_Core.Team(ClientId);

	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
	{
		str_format(pError, ErrorSize, "Invalid client ID: %d", ClientId);
		return false;
	}
	if(!IsValidTeamNumber(Team) && Team != TEAM_SUPER)
	{
		str_format(pError, ErrorSize, "Invalid team number: %d", Team);
		return false;
	}
	if(Team != TEAM_SUPER && m_aTeamState[Team] > ETeamState::OPEN && !m_aPractice[Team] && !m_aTeamFlock[Team])
	{
		str_copy(pError, "This team started already", ErrorSize);
		return false;
	}
	if(CurrentTeam == Team)
	{
		str_copy(pError, "You are in this team already", ErrorSize);
		return false;
	}
	if(!Character(ClientId))
	{
		str_copy(pError, "You can't change teams while you are dead/a spectator.", ErrorSize);
		return false;
	}
	if(Team == TEAM_SUPER && !Character(ClientId)->IsSuper())
	{
		str_copy(pError, "You can't join super team if you don't have super rights", ErrorSize);
		return false;
	}
	if(Team != TEAM_SUPER && Character(ClientId)->m_DDRaceState != ERaceState::NONE && (m_aTeamState[CurrentTeam] < ETeamState::FINISHED || Team != 0))
	{
		str_copy(pError, "You have started racing already", ErrorSize);
		return false;
	}
	// No cheating through noob filter with practice and then leaving team
	if(m_aPractice[CurrentTeam] && !PracticeByDefault())
	{
		str_copy(pError, "You have used practice mode already", ErrorSize);
		return false;
	}

	// you can not join a team which is currently in the process of saving,
	// because the save-process can fail and then the team is reset into the game
	if(Team != TEAM_SUPER && GetSaving(Team))
	{
		str_copy(pError, "This team is currently saving", ErrorSize);
		return false;
	}
	if(CurrentTeam != TEAM_SUPER && GetSaving(CurrentTeam))
	{
		str_copy(pError, "Your team is currently saving", ErrorSize);
		return false;
	}

	return true;
}

bool CGameTeams::SetCharacterTeam(int ClientId, int Team, char *pError, int ErrorSize)
{
	if(!CanJoinTeam(ClientId, Team, pError, ErrorSize))
		return false;

	SetForceCharacterTeam(ClientId, Team);
	return true;
}

void CGameTeams::SetForceCharacterTeam(int ClientId, int Team)
{
	m_aPlayerState[ClientId].m_TeeStarted = false;
	m_aPlayerState[ClientId].m_TeeFinished = false;
	int OldTeam = m_Core.Team(ClientId);

	if(Team != OldTeam && (OldTeam != TEAM_FLOCK || g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO) && OldTeam != TEAM_SUPER && m_aTeamState[OldTeam] != ETeamState::EMPTY)
	{
		bool NoElseInOldTeam = TeamSize(OldTeam) <= 1;
		if(NoElseInOldTeam)
		{
			m_aTeamState[OldTeam] = ETeamState::EMPTY;

			// unlock team when last player leaves
			SetTeamLock(OldTeam, false);
			SetTeamFlock(OldTeam, false);
			ResetRoundState(OldTeam);
			// do not reset SaveTeamResult, because it should be logged into teehistorian even if the team leaves
		}
	}

	m_Core.Team(ClientId, Team);
	UpdateLegacyTeamMap();

	if(OldTeam != Team)
	{
		for(int LoopClientId = 0; LoopClientId < MAX_CLIENTS; ++LoopClientId)
			if(GetPlayer(LoopClientId))
				SendTeamsState(LoopClientId);

		m_aPlayerState[ClientId].m_VotedForPractice = false;
		m_aPlayerState[ClientId].m_SwapTargetClientId = -1;
		Services().World().RemoveEntitiesFromPlayer(ClientId);
	}

	if(Team != TEAM_SUPER && (m_aTeamState[Team] == ETeamState::EMPTY || (m_aTeamLocked[Team] && !m_aTeamFlock[Team])))
	{
		if(!m_aTeamLocked[Team])
			ChangeTeamState(Team, ETeamState::OPEN);

		ResetSwitchers(Team);
	}
}

int CGameTeams::TeamSize(int Team) const
{
	if(Team == TEAM_SUPER)
		return -1;

	int Count = 0;

	for(int i = 0; i < MAX_CLIENTS; ++i)
		if(m_Core.Team(i) == Team)
			Count++;

	return Count;
}

void CGameTeams::ChangeTeamState(int Team, ETeamState State)
{
	m_aTeamState[Team] = State;
}

void CGameTeams::KillTeam(int Team, int NewStrongId, int ExceptId)
{
	CClientMask KilledMask;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(m_Core.Team(i) == Team && Services().Player(i))
		{
			m_aPlayerState[i].m_VotedForPractice = false;
			if(i != ExceptId)
			{
				if(Services().Player(i)->GetCharacter())
					KilledMask.set(i);
				Services().Player(i)->KillCharacter(WEAPON_SELF, false);
				if(NewStrongId != -1 && i != NewStrongId)
				{
					Services().Player(i)->Respawn(true); // spawn the rest of team with weak hook on the killer
				}
			}
		}
	}

	// send the team kill message, the team number can differ per client
	CNetMsg_Sv_KillMsgTeam Msg;
	Msg.m_Team = Team;
	Msg.m_First = NewStrongId;

	// pack one with the real team and id for the recording only, the per client messages are not recorded
	CMsgPacker Packer(&Msg);
	Msg.Pack(&Packer);
	Server()->SendMsg(&Packer, MSGFLAG_NOSEND, SERVER_DEMO_CLIENT);

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!Server()->ClientIngame(i))
			continue;
		Msg.m_Team = TeamForClient(Team, i);
		if(Msg.m_Team == TEAM_FLOCK && Team != TEAM_FLOCK)
		{
			// The client resets prediction for every tee it thinks is in the killed team.
			for(int Killed = 0; Killed < MAX_CLIENTS; Killed++)
			{
				if(!KilledMask.test(Killed))
					continue;
				CNetMsg_Sv_KillMsg KillMsg;
				KillMsg.m_Killer = Killed;
				KillMsg.m_Victim = Killed;
				KillMsg.m_Weapon = WEAPON_SELF;
				KillMsg.m_ModeSpecial = 0;
				Server()->SendPackMsg(&KillMsg, MSGFLAG_VITAL | MSGFLAG_NORECORD, i);
			}
			continue;
		}
		Server()->SendPackMsg(&Msg, MSGFLAG_VITAL | MSGFLAG_NORECORD, i);
	}
}

bool CGameTeams::TeamFinished(int Team)
{
	if(m_aTeamState[Team] != ETeamState::STARTED)
	{
		return false;
	}
	for(int i = 0; i < MAX_CLIENTS; ++i)
		if(m_Core.Team(i) == Team && !m_aPlayerState[i].m_TeeFinished)
			return false;
	return true;
}

CClientMask CGameTeams::TeamMask(int Team, int ExceptId, int Asker, int VersionFlags)
{
	if(Team == TEAM_SUPER)
	{
		if(ExceptId == -1)
			return CClientMask().set();
		return CClientMask().set().reset(ExceptId);
	}

	CPlayer *pAsker = GetPlayer(Asker);
	CInteractions Interact;
	Interact.Init(Asker, pAsker ? pAsker->GetUniqueCid() : 0);
	Interact.FillOwnerConnected(
		m_Core.Team(Asker),
		m_Core.GetSolo(Asker),
		false,
		false); // TODO: these false values make little sense

	CClientMask Mask;
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if(i == ExceptId)
			continue; // Explicitly excluded
		if(!GetPlayer(i))
			continue; // Player doesn't exist
		if(!((Server()->IsSixup(i) && (VersionFlags & CGameServices::FLAG_SIXUP)) ||
			   (!Server()->IsSixup(i) && (VersionFlags & CGameServices::FLAG_SIX))))
			continue;
		if(!m_Controller.CanSeeInteraction(Interact, i))
			continue;

		Mask.set(i);
	}
	return Mask;
}

void CGameTeams::SendTeamsState(int ClientId)
{
	if(g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO)
		return;

	if(!Services().Player(ClientId))
		return;

	CMsgPacker Msg(NETMSGTYPE_SV_TEAMSSTATE);
	CMsgPacker MsgLegacy(NETMSGTYPE_SV_TEAMSSTATELEGACY);

	bool PlayerMappingRequired = !Server()->ClientSupportsServerMaxClients(ClientId);

	for(unsigned i = 0; i < MAX_CLIENTS; i++)
	{
		if(PlayerMappingRequired)
		{
			if(i >= (unsigned)Server()->GetMaxClients(ClientId))
				break;

			// see others selector
			CPlayerMapping::ESeeOthersInd Indicator = Services().PlayerMapping().SeeOthersInd(ClientId, i);
			if(Indicator != CPlayerMapping::ESeeOthersInd::NONE)
			{
				// Team colors (49 and 28) are random and used for see-others feature (+spectate) to cycle the player map
				int Team = -1;
				if(Indicator == CPlayerMapping::ESeeOthersInd::BUTTON)
					Team = 49;
				else if(Indicator == CPlayerMapping::ESeeOthersInd::PLAYER)
					Team = 28;

				if(Team != -1)
				{
					Msg.AddInt(Team);
					MsgLegacy.AddInt(Team);
					continue;
				}
			}
		}

		int Team = 0;
		int TranslatedId = i;
		if(Server()->ReverseTranslate(TranslatedId, ClientId))
		{
			// TeamForClient is also used for the switch state snap and Sv_KillMsgTeam, which have to agree with the teams state
			Team = TeamForClient(m_Core.Team(TranslatedId), ClientId);
		}
		Msg.AddInt(Team);
		MsgLegacy.AddInt(Team);
	}

	int ClientVersion = Services().ClientVersion(ClientId);
	Server()->SendMsg(&Msg, MSGFLAG_VITAL, ClientId);
	if(!Server()->IsSixup(ClientId) && VERSION_DDRACE < ClientVersion && ClientVersion < VERSION_DDNET_MSG_LEGACY)
	{
		Server()->SendMsg(&MsgLegacy, MSGFLAG_VITAL, ClientId);
	}
}

void CGameTeams::UpdateLegacyTeamMap()
{
	// Clients before VERSION_DDNET_128_TEAMS only know team numbers up to LEGACY_TEAM_SUPER. Only whether
	// two team numbers are equal matters to a client, so the teams that such a client cannot represent are
	// renumbered into the team numbers that are currently unused. This keeps collision and hook prediction
	// correct, at the cost of showing a different team number than the one the player joined.
	bool aTeamOccupied[NUM_DDRACE_TEAMS] = {};
	for(int i = 0; i < MAX_CLIENTS; i++)
		aTeamOccupied[m_Core.Team(i)] = true;

	// teams that the client can represent keep their own number
	for(int Team = TEAM_FLOCK; Team < LEGACY_TEAM_SUPER; Team++)
		m_aLegacyTeamMap[Team] = Team;
	for(int Team = LEGACY_TEAM_SUPER; Team < TEAM_SUPER; Team++)
		m_aLegacyTeamMap[Team] = TEAM_FLOCK;
	m_aLegacyTeamMap[TEAM_SUPER] = LEGACY_TEAM_SUPER;

	// the teams that are left get the numbers that no team is currently using
	int NextNumber = TEAM_FLOCK + 1;
	for(int Team = LEGACY_TEAM_SUPER; Team < TEAM_SUPER; Team++)
	{
		if(!aTeamOccupied[Team])
			continue;

		while(NextNumber < LEGACY_TEAM_SUPER && aTeamOccupied[NextNumber])
			NextNumber++;
		if(NextNumber == LEGACY_TEAM_SUPER)
			break; // more teams than the client can represent, the rest stays TEAM_FLOCK

		m_aLegacyTeamMap[Team] = NextNumber;
		NextNumber++;
	}
}

int CGameTeams::TeamForClient(int Team, int ClientId) const
{
	if(ClientSupportsServerNumTeams(ClientId))
		return Team;
	// If the team's slots are not reserved, dont highlight it. Causes mismatch between dummy and main when playermapping is active.
	if(!Server()->ClientSupportsServerMaxClients(ClientId) && !Services().PlayerMapping().ReserveTeamSlots(Team, ClientId))
		return TEAM_FLOCK;
	return m_aLegacyTeamMap[Team];
}

bool CGameTeams::ClientSupportsServerNumTeams(int ClientId) const
{
	const int ClientVersion = Services().ClientVersion(ClientId);
	return ClientVersion >= VERSION_DDNET_128_TEAMS;
}

ERaceState CGameTeams::GetDDRaceState(const CPlayer *Player) const
{
	if(!Player)
		return ERaceState::NONE;

	const CCharacterDDRace *pChar = Character(Player->GetCid());
	if(pChar)
		return pChar->m_DDRaceState;
	return ERaceState::NONE;
}

void CGameTeams::SetDDRaceState(CPlayer *Player, ERaceState DDRaceState)
{
	if(!Player)
		return;

	CCharacterDDRace *pChar = Character(Player->GetCid());
	if(pChar)
		pChar->m_DDRaceState = DDRaceState;
}

int CGameTeams::GetStartTime(CPlayer *Player)
{
	if(!Player)
		return 0;

	CCharacterDDRace *pChar = Character(Player->GetCid());
	if(pChar)
		return pChar->m_StartTime;
	return 0;
}

void CGameTeams::SetStartTime(CPlayer *Player, int StartTime)
{
	if(!Player)
		return;

	CCharacterDDRace *pChar = Character(Player->GetCid());
	if(pChar)
		pChar->m_StartTime = StartTime;
}

void CGameTeams::SetLastTimeCp(CPlayer *Player, int LastTimeCp)
{
	if(!Player)
		return;

	CCharacterDDRace *pChar = Character(Player->GetCid());
	if(pChar)
		pChar->m_LastTimeCp = LastTimeCp;
}

float *CGameTeams::GetCurrentTimeCp(CPlayer *Player)
{
	if(!Player)
		return nullptr;

	CCharacterDDRace *pChar = Character(Player->GetCid());
	if(pChar)
		return pChar->m_aCurrentTimeCp;
	return nullptr;
}

void CGameTeams::OnTeamFinish(int Team, CPlayer **Players, unsigned int Size, int TimeTicks, const char *pTimestamp)
{
	int aPlayerCids[MAX_CLIENTS];

	for(unsigned int i = 0; i < Size; i++)
	{
		aPlayerCids[i] = Players[i]->GetCid();

		if(g_Config.m_SvRejoinTeam0 && g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO && (!IsValidTeamNumber(m_Core.Team(Players[i]->GetCid())) || !m_aTeamLocked[m_Core.Team(Players[i]->GetCid())]))
		{
			SetForceCharacterTeam(Players[i]->GetCid(), TEAM_FLOCK);
			char aBuf[512];
			str_format(aBuf, sizeof(aBuf), "'%s' joined team 0",
				Services().Server()->ClientName(Players[i]->GetCid()));
			Services().SendChat(-1, TEAM_ALL, aBuf);
		}
	}

	if(Size >= (unsigned int)g_Config.m_SvMinTeamSize)
		Score().SaveTeamScore(Team, aPlayerCids, Size, TimeTicks, pTimestamp);
}

void CGameTeams::OnFinish(CPlayer *pPlayer, int TimeTicks, const char *pTimestamp)
{
	if(!pPlayer || !pPlayer->IsPlaying())
		return;

	float Time = TimeTicks / (float)Server()->TickSpeed();

	// TODO:DDRace:btd: this ugly
	const int ClientId = pPlayer->GetCid();
	CPlayerData *pData = Score().PlayerData(ClientId);
	pData->m_SessionFinishes++;
	pData->m_LastFinishTime = Time;

	char aBuf[128];
	SetLastTimeCp(pPlayer, -1);
	// Note that the "finished in" message is parsed by the client
	str_format(aBuf, sizeof(aBuf),
		"%s finished in: %d minute(s) %5.2f second(s)",
		Server()->ClientName(ClientId), (int)Time / 60,
		Time - ((int)Time / 60 * 60));
	if(g_Config.m_SvHideScore)
		Services().SendChatTarget(ClientId, aBuf, CGameServices::FLAG_SIX);
	else
		Services().SendChat(-1, TEAM_ALL, aBuf, -1, CGameServices::FLAG_SIX);

	float Diff = absolute(Time - pData->m_BestTime.value_or(0.0f));

	if(Time - pData->m_BestTime.value_or(0.0f) < 0)
	{
		// new record \o/
		pData->m_RecordStopTick = Server()->Tick() + Server()->TickSpeed();
		pData->m_RecordFinishTime = Time;

		if(Diff >= 60)
			str_format(aBuf, sizeof(aBuf), "New record: %d minute(s) %5.2f second(s) better.",
				(int)Diff / 60, Diff - ((int)Diff / 60 * 60));
		else
			str_format(aBuf, sizeof(aBuf), "New record: %5.2f second(s) better.",
				Diff);
		if(g_Config.m_SvHideScore)
			Services().SendChatTarget(ClientId, aBuf, CGameServices::FLAG_SIX);
		else
			Services().SendChat(-1, TEAM_ALL, aBuf, -1, CGameServices::FLAG_SIX);
	}
	else if(pData->m_BestTime.has_value()) // tee has already finished?
	{
		Server()->StopRecord(ClientId);

		if(Diff <= 0.005f)
		{
			Services().SendChatTarget(ClientId,
				"You finished with your best time.");
		}
		else
		{
			if(Diff >= 60)
				str_format(aBuf, sizeof(aBuf), "%d minute(s) %5.2f second(s) worse, better luck next time.",
					(int)Diff / 60, Diff - ((int)Diff / 60 * 60));
			else
				str_format(aBuf, sizeof(aBuf),
					"%5.2f second(s) worse, better luck next time.",
					Diff);
			Services().SendChatTarget(ClientId, aBuf, CGameServices::FLAG_SIX); // this is private, sent only to the tee
		}
	}
	else
	{
		pData->m_RecordStopTick = Server()->Tick() + Server()->TickSpeed();
		pData->m_RecordFinishTime = Time;
	}

	Score().SendFinish(ClientId, Time, pData->m_BestTime);
	bool CallSaveScore = g_Config.m_SvSaveWorseScores;
	bool NeedToSendNewPersonalRecord = false;
	if(!pData->m_BestTime || Time < pData->m_BestTime)
	{
		// update the score
		pData->Set(Time, GetCurrentTimeCp(pPlayer));
		CallSaveScore = true;
		NeedToSendNewPersonalRecord = true;
		// The map rank can only have moved when the personal best did, and
		// working it out means aggregating every run on this map, so it is
		// asked for then and not after every finish.
		Score().ScheduleReloadPlayerData(ClientId);
	}

	if(CallSaveScore)
		if(g_Config.m_SvNamelessScore || !str_startswith(Server()->ClientName(ClientId), "nameless tee"))
			Score().SaveScore(ClientId, TimeTicks, pTimestamp,
				GetCurrentTimeCp(pPlayer), Score().NotEligibleForFinish(ClientId));

	bool NeedToSendNewServerRecord = false;
	// update server best time
	if(!Score().CurrentRecord().has_value())
	{
		Score().LoadBestTime();
	}
	else if(Time < Score().CurrentRecord())
	{
		// check for nameless
		if(g_Config.m_SvNamelessScore || !str_startswith(Server()->ClientName(ClientId), "nameless tee"))
		{
			Score().SetCurrentRecord(Time);
			NeedToSendNewServerRecord = true;
		}
	}

	SetDDRaceState(pPlayer, ERaceState::FINISHED);
	if(NeedToSendNewServerRecord)
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(Services().Player(i) && Services().Player(i)->GetClientVersion() >= VERSION_DDRACE)
			{
				Score().SendRecord(i);
			}
		}
	}
	if(!NeedToSendNewServerRecord && NeedToSendNewPersonalRecord && pPlayer->GetClientVersion() >= VERSION_DDRACE)
	{
		Score().SendRecord(ClientId);
	}

	int TTime = (int)Time;
	std::optional<float> BestTime = Score().PlayerData(ClientId)->m_BestTime;
	if(!BestTime.has_value() || TTime < BestTime.value())
	{
		Server()->SetClientScore(ClientId, TTime);
	}

	// Confetti
	CCharacter *pChar = pPlayer->GetCharacter();
	Services().CreateFinishEffect(pChar->m_Pos, pChar->TeamMask());
}

CCharacterDDRace *CGameTeams::Character(int ClientId) // NOLINT(readability-make-member-function-const)
{
	return dynamic_cast<CCharacterDDRace *>(Services().Character(ClientId));
}

const CCharacterDDRace *CGameTeams::Character(int ClientId) const
{
	return dynamic_cast<const CCharacterDDRace *>(Services().Character(ClientId));
}

CPlayer *CGameTeams::GetPlayer(int ClientId) // NOLINT(readability-make-member-function-const)
{
	return Services().Player(ClientId);
}

IServer *CGameTeams::Server()
{
	return m_Services.Server();
}

const IServer *CGameTeams::Server() const
{
	return m_Services.Server();
}

void CGameTeams::RequestTeamSwap(CPlayer *pPlayer, CPlayer *pTargetPlayer, int Team)
{
	if(!pPlayer || !pTargetPlayer)
		return;

	char aBuf[512];
	if(m_aPlayerState[pPlayer->GetCid()].m_SwapTargetClientId == pTargetPlayer->GetCid())
	{
		str_format(aBuf, sizeof(aBuf),
			"You have already requested to swap with %s.", Server()->ClientName(pTargetPlayer->GetCid()));

		Services().SendChatTarget(pPlayer->GetCid(), aBuf);
		return;
	}

	// Notification for the swap initiator
	str_format(aBuf, sizeof(aBuf),
		"You have requested to swap with %s. Use /cancelswap to cancel the request.",
		Server()->ClientName(pTargetPlayer->GetCid()));
	Services().SendChatTarget(pPlayer->GetCid(), aBuf);

	// Notification to the target swap player
	str_format(aBuf, sizeof(aBuf),
		"%s has requested to swap with you. To complete the swap process please wait %d seconds and then type /swap %s.",
		Server()->ClientName(pPlayer->GetCid()), g_Config.m_SvSaveSwapGamesDelay, Server()->ClientName(pPlayer->GetCid()));
	Services().SendChatTarget(pTargetPlayer->GetCid(), aBuf);

	// Notification for the remaining team
	str_format(aBuf, sizeof(aBuf),
		"%s has requested to swap with %s.",
		Server()->ClientName(pPlayer->GetCid()), Server()->ClientName(pTargetPlayer->GetCid()));
	// Do not send the team notification for team 0
	if(Team != 0)
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(m_Core.Team(i) == Team && i != pTargetPlayer->GetCid() && i != pPlayer->GetCid())
			{
				Services().SendChatTarget(i, aBuf);
			}
		}
	}

	m_aPlayerState[pPlayer->GetCid()].m_SwapTargetClientId = pTargetPlayer->GetCid();
	m_aPlayerState[pPlayer->GetCid()].m_LastSwap = Server()->Tick();
}

void CGameTeams::SwapTeamCharacters(CCharacterDDRace *pPrimaryCharacter, CCharacterDDRace *pTargetCharacter, int Team)
{
	if(!pPrimaryCharacter || !pTargetCharacter)
		return;
	CPlayer *pPrimaryPlayer = pPrimaryCharacter->GetPlayer();
	CPlayer *pTargetPlayer = pTargetCharacter->GetPlayer();

	char aBuf[128];

	int Since = (Server()->Tick() - m_aPlayerState[pTargetPlayer->GetCid()].m_LastSwap) / Server()->TickSpeed();
	if(Since < g_Config.m_SvSaveSwapGamesDelay)
	{
		str_format(aBuf, sizeof(aBuf),
			"You have to wait %d seconds until you can swap.",
			g_Config.m_SvSaveSwapGamesDelay - Since);

		Services().SendChatTarget(pPrimaryPlayer->GetCid(), aBuf);

		return;
	}

	m_aPlayerState[pPrimaryPlayer->GetCid()].m_SwapTargetClientId = -1;
	m_aPlayerState[pTargetPlayer->GetCid()].m_SwapTargetClientId = -1;

	int TimeoutAfterDelay = g_Config.m_SvSaveSwapGamesDelay + g_Config.m_SvSwapTimeout;
	if(Since >= TimeoutAfterDelay)
	{
		str_format(aBuf, sizeof(aBuf),
			"Your swap request timed out %d seconds ago. Use /swap again to re-initiate it.",
			Since - g_Config.m_SvSwapTimeout);

		Services().SendChatTarget(pPrimaryPlayer->GetCid(), aBuf);

		return;
	}

	CSaveTee PrimarySavedTee;
	PrimarySavedTee.Save(pPrimaryCharacter);

	CSaveTee SecondarySavedTee;
	SecondarySavedTee.Save(pTargetCharacter);

	PrimarySavedTee.Load(pTargetCharacter);
	SecondarySavedTee.Load(pPrimaryCharacter);

	if(Team >= 1 && !m_aTeamFlock[Team])
	{
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
		{
			CCharacterDDRace *pChar = Character(ClientId);
			if(pChar && pChar->Team() == Team && pChar != pPrimaryCharacter && pChar != pTargetCharacter)
				pChar->m_StartTime = pPrimaryCharacter->m_StartTime;
		}
	}
	std::swap(m_aPlayerState[pPrimaryPlayer->GetCid()].m_TeeStarted, m_aPlayerState[pTargetPlayer->GetCid()].m_TeeStarted);
	std::swap(m_aPlayerState[pPrimaryPlayer->GetCid()].m_TeeFinished, m_aPlayerState[pTargetPlayer->GetCid()].m_TeeFinished);
	std::swap(pPrimaryCharacter->GetLastRescueTeeRef(RESCUEMODE_AUTO), pTargetCharacter->GetLastRescueTeeRef(RESCUEMODE_AUTO));
	std::swap(pPrimaryCharacter->GetLastRescueTeeRef(RESCUEMODE_MANUAL), pTargetCharacter->GetLastRescueTeeRef(RESCUEMODE_MANUAL));

	Services().World().SwapClients(pPrimaryPlayer->GetCid(), pTargetPlayer->GetCid());

	if(Services().TeeHistorian())
	{
		Services().TeeHistorian()->RecordPlayerSwap(pPrimaryPlayer->GetCid(), pTargetPlayer->GetCid());
	}

	str_format(aBuf, sizeof(aBuf),
		"%s has swapped with %s.",
		Server()->ClientName(pPrimaryPlayer->GetCid()), Server()->ClientName(pTargetPlayer->GetCid()));

	Services().SendChatTeam(Team, aBuf);
}

void CGameTeams::CancelTeamSwap(CPlayer *pPlayer, int Team)
{
	if(!pPlayer)
		return;
	CPlayerState &PlayerState = m_aPlayerState[pPlayer->GetCid()];

	char aBuf[128];

	// Notification for the swap initiator
	str_format(aBuf, sizeof(aBuf),
		"You have canceled swap with %s.",
		Server()->ClientName(PlayerState.m_SwapTargetClientId));
	Services().SendChatTarget(pPlayer->GetCid(), aBuf);

	// Notification to the target swap player
	str_format(aBuf, sizeof(aBuf),
		"%s has canceled swap with you.",
		Server()->ClientName(pPlayer->GetCid()));
	Services().SendChatTarget(PlayerState.m_SwapTargetClientId, aBuf);

	// Notification for the remaining team
	str_format(aBuf, sizeof(aBuf),
		"%s has canceled swap with %s.",
		Server()->ClientName(pPlayer->GetCid()), Server()->ClientName(PlayerState.m_SwapTargetClientId));
	// Do not send the team notification for team 0
	if(Team != 0)
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(m_Core.Team(i) == Team && i != PlayerState.m_SwapTargetClientId && i != pPlayer->GetCid())
			{
				Services().SendChatTarget(i, aBuf);
			}
		}
	}

	PlayerState.m_SwapTargetClientId = -1;
}

void CGameTeams::ProcessSaveTeam()
{
	for(int Team = 0; Team < NUM_DDRACE_TEAMS; Team++)
	{
		if(m_apSaveTeamResult[Team] == nullptr || !m_apSaveTeamResult[Team]->m_Completed)
			continue;

		int Size = m_apSaveTeamResult[Team]->m_SavedTeam.GetMembersCount();
		int State = -1;

		switch(m_apSaveTeamResult[Team]->m_Status)
		{
		case CScoreSaveResult::SAVE_FALLBACKFILE:
			State = SAVESTATE_FALLBACKFILE;
			break;
		case CScoreSaveResult::SAVE_WARNING:
			State = SAVESTATE_WARNING;
			break;
		case CScoreSaveResult::SAVE_SUCCESS:
			State = SAVESTATE_DONE;
			break;
		case CScoreSaveResult::SAVE_FAILED:
			State = SAVESTATE_ERROR;
			break;
		case CScoreSaveResult::LOAD_FAILED:
		case CScoreSaveResult::LOAD_SUCCESS:
			State = -1;
			break;
		}

		if(State != -1)
		{
			SendSaveCode(
				Team,
				Size,
				State,
				(State == SAVESTATE_DONE) ? "" : m_apSaveTeamResult[Team]->m_aMessage,
				m_apSaveTeamResult[Team]->m_aRequestingPlayer,
				m_apSaveTeamResult[Team]->m_aServer,
				m_apSaveTeamResult[Team]->m_aGeneratedCode,
				m_apSaveTeamResult[Team]->m_aCode);
		}

		if(m_apSaveTeamResult[Team]->m_aBroadcast[0] != '\0')
			Services().SendBroadcast(m_apSaveTeamResult[Team]->m_aBroadcast, -1);

		switch(m_apSaveTeamResult[Team]->m_Status)
		{
		case CScoreSaveResult::SAVE_FALLBACKFILE:
		case CScoreSaveResult::SAVE_WARNING:
		case CScoreSaveResult::SAVE_SUCCESS:
		{
			if(Services().TeeHistorian())
			{
				const char *pSaveState = m_apSaveTeamResult[Team]->m_SavedTeam.GetString();
				if(pSaveState)
				{
					Services().TeeHistorian()->RecordTeamSaveSuccess(
						Team,
						m_apSaveTeamResult[Team]->m_SaveId,
						pSaveState);
				}
			}
			for(int i = 0; i < Size; i++)
			{
				const CSaveTee &SavedTee = m_apSaveTeamResult[Team]->m_SavedTeam.m_pSavedTees[i];
				if(SavedTee.IsHooking())
				{
					const int ClientId = SavedTee.GetClientId();
					if(Services().Player(ClientId) != nullptr)
						Services().SendChatTarget(ClientId, "Start holding the hook before loading the savegame to keep the hook");
				}
			}
			ResetSavedTeam(m_apSaveTeamResult[Team]->m_RequestingPlayer, Team);
			char aSaveId[UUID_MAXSTRSIZE];
			FormatUuid(m_apSaveTeamResult[Team]->m_SaveId, aSaveId, UUID_MAXSTRSIZE);
			dbg_msg("save", "Save successful: %s", aSaveId);
			break;
		}
		case CScoreSaveResult::SAVE_FAILED:
			if(Services().TeeHistorian())
				Services().TeeHistorian()->RecordTeamSaveFailure(Team);
			if(TeamSize(Team) > 0)
			{
				// load weak/strong order to prevent switching weak/strong while saving
				m_apSaveTeamResult[Team]->m_SavedTeam.Load(Services(), this, Team, false);
			}
			break;
		case CScoreSaveResult::LOAD_SUCCESS:
		{
			if(Services().TeeHistorian())
			{
				const char *pSaveState = m_apSaveTeamResult[Team]->m_SavedTeam.GetString();
				if(pSaveState)
				{
					Services().TeeHistorian()->RecordTeamLoadSuccess(
						Team,
						m_apSaveTeamResult[Team]->m_SaveId,
						pSaveState);
				}
			}

			bool TeamValid = false;
			if(TeamSize(Team) > 0)
			{
				// keep current weak/strong order as on some maps there is no other way of switching
				TeamValid = m_apSaveTeamResult[Team]->m_SavedTeam.Load(Services(), this, Team, true);
			}

			if(!TeamValid)
			{
				Services().SendChatTeam(Team, "Your team has been killed because it contains an invalid tee state");
				KillTeam(Team, -1);
			}

			char aSaveId[UUID_MAXSTRSIZE];
			FormatUuid(m_apSaveTeamResult[Team]->m_SaveId, aSaveId, UUID_MAXSTRSIZE);
			dbg_msg("save", "Load successful: %s", aSaveId);
			break;
		}
		case CScoreSaveResult::LOAD_FAILED:
			if(Services().TeeHistorian())
				Services().TeeHistorian()->RecordTeamLoadFailure(Team);
			if(m_apSaveTeamResult[Team]->m_aMessage[0] != '\0')
				Services().SendChatTarget(m_apSaveTeamResult[Team]->m_RequestingPlayer, m_apSaveTeamResult[Team]->m_aMessage);
			break;
		}
		m_apSaveTeamResult[Team] = nullptr;
	}
}

void CGameTeams::OnCharacterSpawn(int ClientId)
{
	m_Core.SetSolo(ClientId, false);
	int Team = m_Core.Team(ClientId);

	if(GetSaving(Team))
		return;

	if(!IsValidTeamNumber(Team) || Team == TEAM_FLOCK || g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO ||
		(!m_aTeamLocked[Team] && !m_aTeamFlock[Team] && m_aTeamState[Team] > ETeamState::OPEN))
	{
		if(g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO)
			SetForceCharacterTeam(ClientId, TEAM_FLOCK);
		else
			SetForceCharacterTeam(ClientId, ClientId); // initialize team
		if(!m_aTeamFlock[Team])
			CheckTeamFinished(Team);
	}

	CPlayer *pPlayer = GetPlayer(ClientId);
	if(!g_Config.m_SvPauseable && pPlayer->IsPaused() == -1 * CPlayer::PAUSE_SPEC && !IsPractice(m_Core.Team(ClientId)))
		pPlayer->Pause(CPlayer::PAUSE_PAUSED, true);
}

void CGameTeams::OnCharacterDeath(int ClientId, int Weapon)
{
	m_Core.SetSolo(ClientId, false);

	int Team = m_Core.Team(ClientId);
	if(GetSaving(Team))
		return;
	bool Locked = TeamLocked(Team) && Weapon != WEAPON_GAME;

	if(g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO && Team != TEAM_SUPER)
	{
		ChangeTeamState(Team, ETeamState::OPEN);
		if(m_aPractice[Team])
		{
			if(Weapon != WEAPON_WORLD)
			{
				ResetRoundState(Team);
			}
			else
			{
				Services().SendChatTeam(Team, "You died, but will stay in practice until you use kill.");
			}
		}
		else
		{
			ResetRoundState(Team);
		}
	}
	else if(Locked)
	{
		SetForceCharacterTeam(ClientId, Team);

		if(GetTeamState(Team) != ETeamState::OPEN && !m_aTeamFlock[m_Core.Team(ClientId)])
		{
			ChangeTeamState(Team, ETeamState::OPEN);

			if(!PracticeByDefault())
			{
				if(!g_Config.m_SvPauseable)
				{
					for(int ClientId1 = 0; ClientId1 < MAX_CLIENTS; ClientId1++)
					{
						if(ClientId1 != ClientId && m_Core.Team(ClientId1) == Team)
						{
							CPlayer *pPlayer = Services().Player(ClientId1);
							if(pPlayer && pPlayer->IsPaused() == -1 * CPlayer::PAUSE_SPEC)
								pPlayer->Pause(CPlayer::PAUSE_PAUSED, true);
						}
					}
				}
				m_aPractice[Team] = false;
			}

			if(TeamSize(Team) > 1)
			{
				// Disband team if the team has more players than allowed.
				if(TeamSize(Team) > g_Config.m_SvMaxTeamSize)
				{
					Services().SendChatTeam(Team, "This team was disbanded because there are more players than allowed in the team.");
					SetTeamLock(Team, false);
					KillTeam(Team, Weapon == WEAPON_SELF ? ClientId : -1, ClientId);
					for(int MemberId = 0; MemberId < MAX_CLIENTS; MemberId++)
					{
						if(m_Core.Team(MemberId) == Team && Services().Player(MemberId))
							SetForceCharacterTeam(MemberId, TEAM_FLOCK);
					}
					return;
				}

				KillTeam(Team, Weapon == WEAPON_SELF ? ClientId : -1, ClientId);

				char aBuf[512];
				str_format(aBuf, sizeof(aBuf), "Everyone in your locked team was killed because '%s' %s.", Server()->ClientName(ClientId), Weapon == WEAPON_SELF ? "killed" : "died");

				Services().SendChatTeam(Team, aBuf);
			}
		}
	}
	else
	{
		if(m_aTeamState[m_Core.Team(ClientId)] == ETeamState::STARTED && !m_aPlayerState[ClientId].m_TeeStarted && !m_aTeamFlock[m_Core.Team(ClientId)])
		{
			char aBuf[128];
			str_format(aBuf, sizeof(aBuf), "This team cannot finish anymore because '%s' left the team before hitting the start", Server()->ClientName(ClientId));
			Services().SendChatTeam(Team, aBuf);
			Services().SendChatTeam(Team, "Enter /practice mode or restart to avoid the entire team being killed in 60 seconds");

			m_aTeamUnfinishableKillTick[Team] = Server()->Tick() + 60 * Server()->TickSpeed();
			ChangeTeamState(Team, ETeamState::STARTED_UNFINISHABLE);
		}
		SetForceCharacterTeam(ClientId, TEAM_FLOCK);
		if(!m_aTeamFlock[m_Core.Team(ClientId)])
			CheckTeamFinished(Team);
	}
}

void CGameTeams::SetTeamLock(int Team, bool Lock)
{
	if(Team != TEAM_FLOCK && IsValidTeamNumber(Team))
		m_aTeamLocked[Team] = Lock;
}

void CGameTeams::SetTeamFlock(int Team, bool Mode)
{
	if(Team != TEAM_FLOCK && IsValidTeamNumber(Team))
		m_aTeamFlock[Team] = Mode;
}

void CGameTeams::ResetInvited(int Team)
{
	m_aInvited[Team].reset();
}

void CGameTeams::SetClientInvited(int Team, int ClientId, bool Invited)
{
	if(Team != TEAM_FLOCK && IsValidTeamNumber(Team))
	{
		if(Invited)
			m_aInvited[Team].set(ClientId);
		else
			m_aInvited[Team].reset(ClientId);
	}
}

void CGameTeams::KillCharacterOrTeam(int ClientId, int Team)
{
	if(g_Config.m_SvSoloServer || !g_Config.m_SvTeam)
	{
		Services().Player(ClientId)->KillCharacter(WEAPON_SELF, true);
	}
	else
	{
		KillTeam(Team, -1);
	}
}

void CGameTeams::ResetSavedTeam(int ClientId, int Team)
{
	if(g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO)
	{
		ChangeTeamState(Team, ETeamState::OPEN);
		ResetRoundState(Team);
	}
	else
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(m_Core.Team(i) == Team && Services().Player(i))
			{
				SetForceCharacterTeam(i, TEAM_FLOCK);
			}
		}
	}
}

std::optional<int> CGameTeams::GetFirstEmptyTeam() const
{
	for(int i = 1; i < TEAM_SUPER; i++)
		if(m_aTeamState[i] == ETeamState::EMPTY)
			return i;
	return std::nullopt;
}

bool CGameTeams::TeeStarted(int ClientId) const
{
	return m_aPlayerState[ClientId].m_TeeStarted;
}

bool CGameTeams::TeeFinished(int ClientId) const
{
	return m_aPlayerState[ClientId].m_TeeFinished;
}

ETeamState CGameTeams::GetTeamState(int Team) const
{
	return m_aTeamState[Team];
}

bool CGameTeams::TeamLocked(int Team) const
{
	if(Team == TEAM_FLOCK || !IsValidTeamNumber(Team))
		return false;

	return m_aTeamLocked[Team];
}

bool CGameTeams::TeamFlock(int Team) const
{
	// this is for team0mode, TEAM_FLOCK is handled differently
	if(Team == TEAM_FLOCK || !IsValidTeamNumber(Team))
		return false;

	return m_aTeamFlock[Team];
}

bool CGameTeams::IsInvited(int Team, int ClientId) const
{
	return m_aInvited[Team].test(ClientId);
}

bool CGameTeams::IsStarted(int Team) const
{
	return m_aTeamState[Team] == ETeamState::STARTED;
}

void CGameTeams::SetStarted(int ClientId, bool Started)
{
	m_aPlayerState[ClientId].m_TeeStarted = Started;
}

void CGameTeams::SetFinished(int ClientId, bool Finished)
{
	m_aPlayerState[ClientId].m_TeeFinished = Finished;
}

void CGameTeams::SetSaving(int TeamId, std::shared_ptr<CScoreSaveResult> &SaveResult)
{
	m_apSaveTeamResult[TeamId] = SaveResult;
}

bool CGameTeams::GetSaving(int TeamId) const
{
	if(!IsValidTeamNumber(TeamId))
		return false;
	if(g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO && TeamId == TEAM_FLOCK)
		return false;

	return m_apSaveTeamResult[TeamId] != nullptr;
}

void CGameTeams::SetPractice(int Team, bool Enabled)
{
	if(!IsValidTeamNumber(Team))
		return;
	if(g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO && Team == TEAM_FLOCK)
	{
		// allow to enable practice in team 0, for practice by default
		if(!g_Config.m_SvTestingCommands)
			return;
	}

	m_aPractice[Team] = Enabled;
}

bool CGameTeams::IsPractice(int Team) const
{
	if(!IsValidTeamNumber(Team))
		return false;
	if(g_Config.m_SvTeam != SV_TEAM_FORCED_SOLO && Team == TEAM_FLOCK)
	{
		if(PracticeByDefault())
			return true;

		return false;
	}

	return m_aPractice[Team];
}

bool CGameTeams::IsValidTeamNumber(int Team) const
{
	return Team >= TEAM_FLOCK && Team < NUM_DDRACE_TEAMS - 1; // no TEAM_SUPER
}
