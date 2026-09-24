/* (c) Rajh, Redix and Sushi. */

#include "ghost.h"

#include <base/dbg.h>
#include <base/log.h>
#include <base/mem.h>
#include <base/process.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/ghost.h>
#include <engine/graphics.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/client/components/players.h>
#include <game/client/components/skins.h>
#include <game/client/gameclient.h>
#include <game/client/race.h>

#include <algorithm>
#include <ctime>

const char *CGhost::ms_pGhostDir = "ghosts";

static const LOG_COLOR LOG_COLOR_GHOST{165, 153, 153};

void CGhost::SetGhostSkinData(CGhostSkin *pSkin, const char *pSkinName, int UseCustomColor, int ColorBody, int ColorFeet)
{
	StrToInts(pSkin->m_aSkin, std::size(pSkin->m_aSkin), pSkinName);
	pSkin->m_UseCustomColor = UseCustomColor;
	pSkin->m_ColorBody = ColorBody;
	pSkin->m_ColorFeet = ColorFeet;
}

CGhost::CGhostPath::CGhostPath(CGhostPath &&Other) noexcept :
	m_NumItems(Other.m_NumItems), m_vpChunks(std::move(Other.m_vpChunks))
{
	Other.m_NumItems = 0;
	Other.m_vpChunks.clear();
}

CGhost::CGhostPath &CGhost::CGhostPath::operator=(CGhostPath &&Other) noexcept
{
	Reset();
	m_NumItems = Other.m_NumItems;
	m_vpChunks = std::move(Other.m_vpChunks);
	Other.m_NumItems = 0;
	Other.m_vpChunks.clear();
	return *this;
}

void CGhost::CGhostPath::Reset()
{
	for(auto &pChunk : m_vpChunks)
		free(pChunk);
	m_vpChunks.clear();
	m_NumItems = 0;
}

bool CGhost::CGhostPath::SetSize(int Items)
{
	const int Chunks = m_vpChunks.size();
	const int NeededChunks = (Items + CHUNK_SIZE - 1) / CHUNK_SIZE;

	if(NeededChunks > Chunks)
	{
		m_vpChunks.resize(NeededChunks, nullptr);
		for(int i = Chunks; i < NeededChunks; i++)
		{
			CGhostCharacter *pNewChunk = (CGhostCharacter *)calloc(CHUNK_SIZE, sizeof(CGhostCharacter));
			if(pNewChunk == nullptr)
			{
				log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to allocate ghost path chunk data for %d items", Items);
				return false;
			}
			m_vpChunks[i] = pNewChunk;
		}
	}

	m_NumItems = Items;
	return true;
}

bool CGhost::CGhostPath::Add(const CGhostCharacter &Char)
{
	if(SetSize(m_NumItems + 1))
	{
		*Get(m_NumItems - 1) = Char;
		return true;
	}
	return false;
}

CGhostCharacter *CGhost::CGhostPath::Get(int Index)
{
	return const_cast<CGhostCharacter *>(static_cast<const CGhostPath *>(this)->Get(Index));
}

const CGhostCharacter *CGhost::CGhostPath::Get(int Index) const
{
	dbg_assert(Index >= 0 && Index < m_NumItems, "Invalid Index: %d", Index);
	const int Chunk = Index / CHUNK_SIZE;
	const int Pos = Index % CHUNK_SIZE;
	return &m_vpChunks[Chunk][Pos];
}

int CGhost::CGhostPath::FindFirstAtOrAfterTick(int Tick) const
{
	int Begin = 0;
	int End = m_NumItems;
	while(Begin < End)
	{
		const int Middle = Begin + (End - Begin) / 2;
		if(Get(Middle)->m_Tick < Tick)
			Begin = Middle + 1;
		else
			End = Middle;
	}
	return Begin < m_NumItems ? Begin : -1;
}

void CGhost::GetPath(char *pBuf, int Size, const char *pPlayerName, int Time) const
{
	const char *pMap = GameClient()->Map()->BaseName();
	SHA256_DIGEST Sha256 = GameClient()->Map()->Sha256();
	char aSha256[SHA256_MAXSTRSIZE];
	sha256_str(Sha256, aSha256, sizeof(aSha256));

	char aPlayerName[MAX_NAME_LENGTH];
	str_copy(aPlayerName, pPlayerName);
	str_sanitize_filename(aPlayerName);

	char aTimestamp[32];
	str_timestamp_format(aTimestamp, sizeof(aTimestamp), TimestampFormat::NOSPACE);

	if(Time < 0)
		str_format(pBuf, Size, "%s/%s_%s_%s_tmp_%d.gho", ms_pGhostDir, pMap, aPlayerName, aSha256, process_id());
	else
		str_format(pBuf, Size, "%s/%s_%s_%d.%03d_%s_%s.gho", ms_pGhostDir, pMap, aPlayerName, Time / 1000, Time % 1000, aTimestamp, aSha256);
}

void CGhost::AddInfos(const CNetObj_Character *pChar, const CNetObj_DDNetCharacter *pDDnetChar)
{
	int NumTicks = m_CurGhost.m_Path.Size();

	// do not start writing to file as long as we still touch the start line
	if(g_Config.m_ClRaceSaveGhost && !GhostRecorder()->IsRecording() && NumTicks > 0)
	{
		GetPath(m_aTmpFilename, sizeof(m_aTmpFilename), m_CurGhost.m_aPlayer);
		if(GhostRecorder()->Start(m_aTmpFilename, GameClient()->Map()->BaseName(), GameClient()->Map()->Sha256(), m_CurGhost.m_aPlayer))
		{
			GhostRecorder()->WriteData(GHOSTDATA_TYPE_START_TICK, &m_CurGhost.m_StartTick, sizeof(int));
			GhostRecorder()->WriteData(GHOSTDATA_TYPE_SKIN, &m_CurGhost.m_Skin, sizeof(CGhostSkin));
			for(int i = 0; i < NumTicks; i++)
				GhostRecorder()->WriteData(GHOSTDATA_TYPE_CHARACTER, m_CurGhost.m_Path.Get(i), sizeof(CGhostCharacter));
		}
	}

	CGhostCharacter GhostChar;
	NetObjToGhostCharacter(&GhostChar, pChar, pDDnetChar);
	const bool AddedGhostChar = m_CurGhost.m_Path.Add(GhostChar);
	if(GhostRecorder()->IsRecording())
	{
		GhostRecorder()->WriteData(GHOSTDATA_TYPE_CHARACTER, &GhostChar, sizeof(CGhostCharacter));
	}
	if(!AddedGhostChar)
	{
		StopRecord();
	}
}

int CGhost::GetSlot() const
{
	for(int i = 0; i < MAX_ACTIVE_GHOSTS; i++)
		if(m_aActiveGhosts[i].Empty())
			return i;
	return -1;
}

int CGhost::FreeSlots() const
{
	int Num = 0;
	for(const auto &ActiveGhost : m_aActiveGhosts)
		if(ActiveGhost.Empty())
			Num++;
	return Num;
}

void CGhost::CheckStart()
{
	int RaceTick = -GameClient()->Snap().m_pGameInfoObj->m_WarmupTimer;
	int RenderTick = m_NewRenderTick;

	if(GameClient()->LastRaceTick() != RaceTick && Sessions()->GameTick(Sessions()->FocusedSessionId(), GameClient()->ActiveConnection()) - RaceTick < Sessions()->GameTickSpeed())
	{
		if(m_Rendering && m_RenderingStartedByServer) // race restarted: stop rendering
			StopRender();
		if(m_Recording && GameClient()->LastRaceTick() != -1) // race restarted: activate restarting for local start detection so we have a smooth transition
			m_AllowRestart = true;
		if(GameClient()->LastRaceTick() == -1) // no restart: reset rendering preparations
			m_NewRenderTick = -1;
		if(GhostRecorder()->IsRecording()) // race restarted: stop recording
			GhostRecorder()->Stop(0, -1);
		int StartTick = RaceTick;

		if(GameClient()->FocusedGameInfo().m_BugDDRaceGhost) // the client recognizes the start one tick earlier than ddrace servers
			StartTick--;
		StartRecord(StartTick);
		RenderTick = StartTick;
	}

	TryRenderStart(RenderTick, true);
}

void CGhost::CheckStartLocal(bool Predicted)
{
	if(Predicted) // rendering
	{
		int RenderTick = m_NewRenderTick;

		vec2 PrevPos = GameClient()->m_PredictedPrevChar.m_Pos;
		vec2 Pos = GameClient()->m_PredictedChar.m_Pos;
		if(((!m_Rendering && RenderTick == -1) || m_AllowRestart) && GameClient()->RaceHelper()->IsStart(PrevPos, Pos))
		{
			if(m_Rendering && !m_RenderingStartedByServer) // race restarted: stop rendering
				StopRender();
			RenderTick = Sessions()->PredGameTick(Sessions()->FocusedSessionId(), GameClient()->ActiveConnection());
		}

		TryRenderStart(RenderTick, false);
	}
	else // recording
	{
		int PrevTick = GameClient()->Snap().m_pLocalPrevCharacter->m_Tick;
		int CurTick = GameClient()->Snap().m_pLocalCharacter->m_Tick;
		vec2 PrevPos = vec2(GameClient()->Snap().m_pLocalPrevCharacter->m_X, GameClient()->Snap().m_pLocalPrevCharacter->m_Y);
		vec2 Pos = vec2(GameClient()->Snap().m_pLocalCharacter->m_X, GameClient()->Snap().m_pLocalCharacter->m_Y);

		// detecting death, needed because race allows immediate respawning
		if((!m_Recording || m_AllowRestart) && m_LastDeathTick < PrevTick)
		{
			// estimate the exact start tick
			int RecordTick = -1;
			int TickDiff = CurTick - PrevTick;
			for(int i = 0; i < TickDiff; i++)
			{
				if(GameClient()->RaceHelper()->IsStart(mix(PrevPos, Pos, (float)i / TickDiff), mix(PrevPos, Pos, (float)(i + 1) / TickDiff)))
				{
					RecordTick = PrevTick + i + 1;
					if(!m_AllowRestart)
						break;
				}
			}
			if(RecordTick != -1)
			{
				if(GhostRecorder()->IsRecording()) // race restarted: stop recording
					GhostRecorder()->Stop(0, -1);
				StartRecord(RecordTick);
			}
		}
	}
}

void CGhost::TryRenderStart(int Tick, bool ServerControl)
{
	// only restart rendering if it did not change since last tick to prevent stuttering
	if(m_NewRenderTick != -1 && m_NewRenderTick == Tick)
	{
		StartRender(Tick);
		Tick = -1;
		m_RenderingStartedByServer = ServerControl;
	}
	m_NewRenderTick = Tick;
}

void CGhost::OnNewSnapshot()
{
	if(!GameClient()->FocusedGameInfo().m_Race || !g_Config.m_ClRaceGhost || Client()->State() != IClient::STATE_ONLINE)
		return;
	if(!GameClient()->Snap().m_pGameInfoObj || GameClient()->Snap().m_SpecInfo.m_Active || !GameClient()->Snap().m_pLocalCharacter || !GameClient()->Snap().m_pLocalPrevCharacter)
		return;

	const bool RaceFlag = GameClient()->Snap().m_pGameInfoObj->m_GameStateFlags & GAMESTATEFLAG_RACETIME;
	const bool ServerControl = RaceFlag && g_Config.m_ClRaceGhostServerControl;

	if(!ServerControl)
		CheckStartLocal(false);
	else
		CheckStart();

	if(m_Recording)
		AddInfos(GameClient()->Snap().m_pLocalCharacter, (GameClient()->Snap().m_LocalClientId != -1 && GameClient()->Snap().m_aCharacters[GameClient()->Snap().m_LocalClientId].m_HasExtendedData) ? &GameClient()->Snap().m_aCharacters[GameClient()->Snap().m_LocalClientId].m_ExtendedData : nullptr);
}

void CGhost::OnNewPredictedSnapshot()
{
	if(!GameClient()->FocusedGameInfo().m_Race || !g_Config.m_ClRaceGhost || Client()->State() != IClient::STATE_ONLINE)
		return;
	if(!GameClient()->Snap().m_pGameInfoObj || GameClient()->Snap().m_SpecInfo.m_Active || !GameClient()->Snap().m_pLocalCharacter || !GameClient()->Snap().m_pLocalPrevCharacter)
		return;

	const bool RaceFlag = GameClient()->Snap().m_pGameInfoObj->m_GameStateFlags & GAMESTATEFLAG_RACETIME;
	const bool ServerControl = RaceFlag && g_Config.m_ClRaceGhostServerControl;

	if(!ServerControl)
		CheckStartLocal(true);
}

template<typename F>
void CGhost::ForEachGhostFrame(const CGameState &State, const CGameTickInfo &Time, F &&Function) const
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	// Play the ghost
	if(!m_Rendering || !g_Config.m_ClRaceShowGhost)
		return;

	int PlaybackTick = Time.m_PredGameTick - m_StartRenderTick;

	for(const auto &Ghost : m_aActiveGhosts)
	{
		if(!Ghost.Ready())
			continue;

		int GhostTick = Ghost.m_StartTick + PlaybackTick;
		const int CurPos = Ghost.m_Path.FindFirstAtOrAfterTick(GhostTick);
		if(CurPos < 0)
			continue;

		int PrevPos = std::max(0, CurPos - 1);
		if(Ghost.m_Path.Get(PrevPos)->m_Tick > GhostTick)
			continue;

		CNetObj_Character Player, Prev;
		GhostCharacterToNetObj(&Player, Ghost.m_Path.Get(CurPos));
		GhostCharacterToNetObj(&Prev, Ghost.m_Path.Get(PrevPos));

		int TickDiff = Player.m_Tick - Prev.m_Tick;
		float IntraTick = 0.f;
		if(TickDiff > 0)
			IntraTick = (GhostTick - Prev.m_Tick - 1 + Time.m_PredIntraGameTick) / TickDiff;

		Player.m_AttackTick += Time.m_GameTick - GhostTick;

		const CTeeRenderInfo *pRenderInfo = &Ghost.m_pManagedTeeRenderInfo->TeeRenderInfo();
		CTeeRenderInfo GhostNinjaRenderInfo;
		if(Player.m_Weapon == WEAPON_NINJA && g_Config.m_ClShowNinja)
		{
			// change the skin for the ghost to the ninja
			GhostNinjaRenderInfo = Ghost.m_pManagedTeeRenderInfo->TeeRenderInfo();
			GhostNinjaRenderInfo.ApplySkin(GameClient()->m_Players.NinjaTeeRenderInfo()->TeeRenderInfo());
			GhostNinjaRenderInfo.m_CustomColoredSkin = State.HasGameInfo() && (State.GameInfo().m_GameFlags & GAMEFLAG_TEAMS) != 0;
			if(!GhostNinjaRenderInfo.m_CustomColoredSkin)
			{
				GhostNinjaRenderInfo.m_ColorBody = ColorRGBA(1, 1, 1);
				GhostNinjaRenderInfo.m_ColorFeet = ColorRGBA(1, 1, 1);
			}
			pRenderInfo = &GhostNinjaRenderInfo;
		}

		Function(Prev, Player, *pRenderInfo, IntraTick);
	}
}

void CGhost::UpdatePresentation(const CPresentationContext &Context)
{
	if(Context.m_Playback == EPresentationPlayback::PAUSED)
		return;
	ForEachGhostFrame(Context.m_State, Context.m_Time, [&](const CNetObj_Character &Prev, const CNetObj_Character &Player, const CTeeRenderInfo &RenderInfo, float IntraTick) {
		GameClient()->m_Players.UpdatePlayerPresentation(Context, &Prev, &Player, &RenderInfo, -2, IntraTick);
	});
}

void CGhost::OnRender(const CRenderContext &Context)
{
	CScreenRect ScreenRect(Context.m_VisibleWorldRect.m_TopLeft, Context.m_VisibleWorldRect.m_BottomRight);
	ScreenRect.Expand(100.0f);
	ForEachGhostFrame(Context.m_State, Context.m_Time, [&](const CNetObj_Character &Prev, const CNetObj_Character &Player, const CTeeRenderInfo &RenderInfo, float IntraTick) {
		GameClient()->m_Players.RenderHook(Context, ScreenRect, &Prev, &Player, &RenderInfo, -2, IntraTick);
		GameClient()->m_Players.RenderPlayer(Context, ScreenRect, &Prev, &Player, &RenderInfo, -2, IntraTick);
	});
}

void CGhost::UpdateTeeRenderInfo(CGhostItem &Ghost)
{
	CSkinDescriptor SkinDescriptor;
	SkinDescriptor.m_Flags = CSkinDescriptor::FLAG_SIX;
	IntsToStr(Ghost.m_Skin.m_aSkin, std::size(Ghost.m_Skin.m_aSkin), SkinDescriptor.m_aSkinName, std::size(SkinDescriptor.m_aSkinName));
	if(!CSkin::IsValidName(SkinDescriptor.m_aSkinName))
	{
		str_copy(SkinDescriptor.m_aSkinName, "default");
	}

	CTeeRenderInfo TeeRenderInfo;
	TeeRenderInfo.ApplyColors(Ghost.m_Skin.m_UseCustomColor, Ghost.m_Skin.m_ColorBody, Ghost.m_Skin.m_ColorFeet);
	TeeRenderInfo.m_Size = 64.0f;

	Ghost.m_pManagedTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(TeeRenderInfo, SkinDescriptor);
}

void CGhost::StartRecord(int Tick)
{
	m_Recording = true;
	m_CurGhost.Reset();
	m_CurGhost.m_StartTick = Tick;

	const CGameClient::CClientData *pData = &GameClient()->m_aClients[GameClient()->Snap().m_LocalClientId];
	str_copy(m_CurGhost.m_aPlayer, Client()->PlayerName());
	SetGhostSkinData(&m_CurGhost.m_Skin, pData->m_aSkinName, pData->m_UseCustomColor, pData->m_ColorBody, pData->m_ColorFeet);
	UpdateTeeRenderInfo(m_CurGhost);
}

void CGhost::StopRecord(int Time)
{
	m_Recording = false;
	bool RecordingToFile = GhostRecorder()->IsRecording();

	CGhostListItem *pOwnGhost = GetOwnGhost();
	const bool StoreGhost = Time > 0 && (!pOwnGhost || Time < pOwnGhost->m_Time || !g_Config.m_ClRaceGhostSaveBest);

	if(RecordingToFile)
		GhostRecorder()->Stop(m_CurGhost.m_Path.Size(), StoreGhost ? Time : -1);

	if(StoreGhost)
	{
		// add to active ghosts
		int Slot = GetSlot();
		if(Slot != -1 && (!pOwnGhost || Time < pOwnGhost->m_Time))
			m_aActiveGhosts[Slot] = std::move(m_CurGhost);

		if(pOwnGhost && pOwnGhost->Active() && Time < pOwnGhost->m_Time)
			Unload(pOwnGhost->m_Slot);

		// create ghost item
		CGhostListItem Item;
		if(RecordingToFile)
			GetPath(Item.m_aFilename, sizeof(Item.m_aFilename), m_CurGhost.m_aPlayer, Time);
		str_copy(Item.m_aPlayer, m_CurGhost.m_aPlayer);
		Item.m_Time = Time;
		Item.m_Slot = Slot;

		// save new ghost file
		if(Item.HasFile())
			Storage()->RenameFile(m_aTmpFilename, Item.m_aFilename, IStorage::TYPE_SAVE);

		// add item to menu list
		UpdateOwnGhost(Item);
	}

	m_aTmpFilename[0] = '\0';
	m_CurGhost.Reset();
}

void CGhost::StartRender(int Tick)
{
	m_Rendering = true;
	m_StartRenderTick = Tick;
}

void CGhost::StopRender()
{
	m_Rendering = false;
	m_NewRenderTick = -1;
}

CGhost::CGhostLoadJob::CGhostLoadJob(std::unique_ptr<CGhostLoader> pGhostLoader, IStorage *pStorage, const char *pFilename, const char *pMapName, const SHA256_DIGEST &MapSha256, unsigned MapCrc) :
	CAssetJob(pStorage, pFilename, IStorage::TYPE_SAVE),
	m_pGhostLoader(std::move(pGhostLoader)),
	m_MapSha256(MapSha256),
	m_MapCrc(MapCrc)
{
	str_copy(m_aMapName, pMapName);
}

bool CGhost::CGhostLoadJob::Process()
{
	if(!m_pGhostLoader->LoadFromMemory(TakeData(), CAssetJob::Path(), m_aMapName, m_MapSha256, m_MapCrc))
		return false;

	const CGhostInfo *pInfo = m_pGhostLoader->GetInfo();
	if(!m_Path.SetSize(pInfo->m_NumTicks))
	{
		m_Path.Reset();
		m_pGhostLoader->Close();
		return false;
	}
	str_copy(m_aPlayer, pInfo->m_aOwner);

	int Index = 0;
	bool FoundSkin = false;
	bool FoundCharacterNoTick = false;
	bool FoundCharacterTick = false;
	bool Error = false;

	int Type;
	while(m_pGhostLoader->ReadNextType(&Type))
	{
		if(Index == pInfo->m_NumTicks && (Type == GHOSTDATA_TYPE_CHARACTER || Type == GHOSTDATA_TYPE_CHARACTER_NO_TICK))
		{
			log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read ghost data: too many ghost characters");
			Error = true;
			break;
		}

		if(Type == GHOSTDATA_TYPE_SKIN && !FoundSkin)
		{
			if(!m_pGhostLoader->ReadData(Type, &m_Skin, sizeof(CGhostSkin)))
			{
				log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read ghost data: failed to read skin");
				Error = true;
				break;
			}
			FoundSkin = true;
		}
		else if(Type == GHOSTDATA_TYPE_CHARACTER_NO_TICK)
		{
			if(FoundCharacterTick)
			{
				log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read ghost data: ghost character with and without tick cannot be mixed");
				Error = true;
				break;
			}
			else if(!m_pGhostLoader->ReadData(Type, m_Path.Get(Index++), sizeof(CGhostCharacter_NoTick)))
			{
				log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read ghost data: failed to read ghost character (without tick)");
				Error = true;
				break;
			}
			FoundCharacterNoTick = true;
		}
		else if(Type == GHOSTDATA_TYPE_CHARACTER)
		{
			if(FoundCharacterNoTick)
			{
				log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read ghost data: ghost character with and without tick cannot be mixed");
				Error = true;
				break;
			}
			else if(!m_pGhostLoader->ReadData(Type, m_Path.Get(Index++), sizeof(CGhostCharacter)))
			{
				log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read ghost data: failed to read ghost character (with tick)");
				Error = true;
				break;
			}
			FoundCharacterTick = true;
		}
		else if(Type == GHOSTDATA_TYPE_START_TICK)
		{
			if(!m_pGhostLoader->ReadData(Type, &m_StartTick, sizeof(int)))
			{
				log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read ghost data: failed to read start tick");
				Error = true;
				break;
			}
		}
	}

	m_pGhostLoader->Close();

	if(!Error && Index != pInfo->m_NumTicks)
	{
		log_error_color(LOG_COLOR_GHOST, "ghost", "Failed to read all ghost data (got '%d' ticks, wanted '%d' ticks)", Index, pInfo->m_NumTicks);
		Error = true;
	}

	if(Error)
	{
		m_Path.Reset();
		return false;
	}

	if(FoundCharacterNoTick)
	{
		int StartTick = 0;
		for(int i = 1; i < pInfo->m_NumTicks; i++) // estimate start tick
			if(m_Path.Get(i)->m_AttackTick != m_Path.Get(i - 1)->m_AttackTick)
				StartTick = m_Path.Get(i)->m_AttackTick - i;
		for(int i = 0; i < pInfo->m_NumTicks; i++)
			m_Path.Get(i)->m_Tick = StartTick + i;
	}

	if(m_StartTick == -1)
		m_StartTick = m_Path.Get(0)->m_Tick;

	if(!FoundSkin)
	{
		SetGhostSkinData(&m_Skin, "default", 0, 0, 0);
	}
	return true;
}

int CGhost::Load(const char *pFilename)
{
	int Slot = GetSlot();
	if(Slot == -1)
		return -1;

	auto pGhostLoader = std::make_unique<CGhostLoader>();
	pGhostLoader->Init(Storage());

	CGhostItem *pGhost = &m_aActiveGhosts[Slot];
	pGhost->Reset();
	pGhost->m_LoadResource = GameClient()->AssetLoader().Load(std::make_shared<CGhostLoadJob>(
		std::move(pGhostLoader), Storage(), pFilename, GameClient()->Map()->BaseName(),
		GameClient()->Map()->Sha256(), GameClient()->Map()->Crc()));

	return Slot;
}

void CGhost::OnUpdate()
{
	UpdateGhostlistScan();
	for(int Slot = 0; Slot < MAX_ACTIVE_GHOSTS; Slot++)
	{
		CGhostItem &Ghost = m_aActiveGhosts[Slot];
		if(!Ghost.m_LoadResource || !Ghost.m_LoadResource.IsFinished())
			continue;

		CTypedAssetResource<CGhostLoadJob> Resource = std::move(Ghost.m_LoadResource);
		if(!Resource.IsReady())
		{
			OnGhostLoadFailed(Slot);
			continue;
		}

		CGhostLoadJob &Job = Resource.Result();
		Ghost.m_Skin = Job.Skin();
		Ghost.m_Path = std::move(Job.GhostPath());
		Ghost.m_StartTick = Job.StartTick();
		str_copy(Ghost.m_aPlayer, Job.Player());
		UpdateTeeRenderInfo(Ghost);
	}
}

void CGhost::Unload(int Slot)
{
	m_aActiveGhosts[Slot].Reset();
}

void CGhost::UnloadAll()
{
	for(int i = 0; i < MAX_ACTIVE_GHOSTS; i++)
		Unload(i);
}

void CGhost::SaveGhost(CGhostListItem *pItem)
{
	int Slot = pItem->m_Slot;
	if(!pItem->Active() || pItem->HasFile() || !m_aActiveGhosts[Slot].Ready() || GhostRecorder()->IsRecording())
		return;

	CGhostItem *pGhost = &m_aActiveGhosts[Slot];

	int NumTicks = pGhost->m_Path.Size();
	GetPath(pItem->m_aFilename, sizeof(pItem->m_aFilename), pItem->m_aPlayer, pItem->m_Time);
	if(!GhostRecorder()->Start(pItem->m_aFilename, GameClient()->Map()->BaseName(), GameClient()->Map()->Sha256(), pItem->m_aPlayer))
	{
		return;
	}

	GhostRecorder()->WriteData(GHOSTDATA_TYPE_START_TICK, &pGhost->m_StartTick, sizeof(int));
	GhostRecorder()->WriteData(GHOSTDATA_TYPE_SKIN, &pGhost->m_Skin, sizeof(CGhostSkin));
	for(int i = 0; i < NumTicks; i++)
		GhostRecorder()->WriteData(GHOSTDATA_TYPE_CHARACTER, pGhost->m_Path.Get(i), sizeof(CGhostCharacter));

	GhostRecorder()->Stop(NumTicks, pItem->m_Time);
}

CGhost::CGhostlistScanJob::CGhostlistScanJob(IStorage *pStorage, std::unique_ptr<CGhostLoader> pGhostLoader, const char *pGhostDir, const char *pMapName, const SHA256_DIGEST &MapSha256, unsigned MapCrc) :
	m_pStorage(pStorage), m_pGhostLoader(std::move(pGhostLoader)), m_MapSha256(MapSha256), m_MapCrc(MapCrc)
{
	str_copy(m_aGhostDir, pGhostDir);
	str_copy(m_aMapName, pMapName);
}

int CGhost::CGhostlistScanJob::FetchCallback(const CFsFileInfo *pInfo, int IsDir, int StorageType, void *pUser)
{
	CGhostlistScanJob *pSelf = static_cast<CGhostlistScanJob *>(pUser);
	if(IsDir || !str_endswith(pInfo->m_pName, ".gho") || !str_startswith(pInfo->m_pName, pSelf->m_aMapName))
		return 0;

	char aFilename[IO_MAX_PATH_LENGTH];
	str_format(aFilename, sizeof(aFilename), "%s/%s", pSelf->m_aGhostDir, pInfo->m_pName);

	CGhostInfo Info;
	if(!pSelf->m_pGhostLoader->GetGhostInfo(aFilename, &Info, pSelf->m_aMapName, pSelf->m_MapSha256, pSelf->m_MapCrc))
		return 0;

	CGhostListItem Item;
	str_copy(Item.m_aFilename, aFilename);
	str_copy(Item.m_aPlayer, Info.m_aOwner);
	Item.m_Date = pInfo->m_TimeModified;
	Item.m_Time = Info.m_Time;
	if(Item.m_Time > 0)
		pSelf->m_vGhosts.push_back(Item);

	return 0;
}

void CGhost::CGhostlistScanJob::Run()
{
	m_pStorage->ListDirectoryInfo(IStorage::TYPE_ALL, m_aGhostDir, FetchCallback, this);
}

void CGhost::GhostlistPopulate()
{
	if(m_pGhostlistScanJob)
		m_pGhostlistScanJob->Abort();
	m_vGhosts.clear();

	auto pGhostLoader = std::make_unique<CGhostLoader>();
	pGhostLoader->Init(Storage());
	m_pGhostlistScanJob = std::make_shared<CGhostlistScanJob>(Storage(), std::move(pGhostLoader),
		GetGhostDir(), GameClient()->Map()->BaseName(),
		GameClient()->Map()->Sha256(), GameClient()->Map()->Crc());
	Engine()->AddJob(m_pGhostlistScanJob);
}

void CGhost::UpdateGhostlistScan()
{
	if(!m_pGhostlistScanJob || !m_pGhostlistScanJob->Done())
		return;

	const bool Aborted = m_pGhostlistScanJob->State() != IJob::STATE_DONE;
	std::shared_ptr<CGhostlistScanJob> pJob = std::move(m_pGhostlistScanJob);
	if(Aborted)
		return;

	m_vGhosts = std::move(pJob->Ghosts());
	SortGhostlist();

	CGhostListItem *pOwnGhost = nullptr;
	for(auto &Ghost : m_vGhosts)
	{
		Ghost.m_Failed = false;
		if(str_comp(Ghost.m_aPlayer, Client()->PlayerName()) == 0 && (!pOwnGhost || Ghost.m_Time < pOwnGhost->m_Time))
			pOwnGhost = &Ghost;
	}

	if(pOwnGhost)
	{
		pOwnGhost->m_Own = true;
		pOwnGhost->m_Slot = Load(pOwnGhost->m_aFilename);
	}
}

void CGhost::OnGhostLoadFailed(int Slot)
{
	for(CGhostListItem &Ghost : m_vGhosts)
	{
		if(Ghost.m_Slot == Slot)
		{
			Ghost.m_Slot = -1;
			Ghost.m_Failed = true;
		}
	}
}

CGhost::CGhostListItem *CGhost::GetOwnGhost()
{
	for(auto &Ghost : m_vGhosts)
		if(Ghost.m_Own)
			return &Ghost;
	return nullptr;
}

void CGhost::UpdateOwnGhost(CGhostListItem Item)
{
	int Own = -1;
	for(size_t i = 0; i < m_vGhosts.size(); i++)
		if(m_vGhosts[i].m_Own)
			Own = i;

	if(Own == -1)
	{
		Item.m_Own = true;
	}
	else if(g_Config.m_ClRaceGhostSaveBest && (Item.HasFile() || !m_vGhosts[Own].HasFile()))
	{
		Item.m_Own = true;
		DeleteGhostItem(Own);
	}
	else if(m_vGhosts[Own].m_Time > Item.m_Time)
	{
		Item.m_Own = true;
		m_vGhosts[Own].m_Own = false;
		m_vGhosts[Own].m_Slot = -1;
	}
	else
	{
		Item.m_Own = false;
		Item.m_Slot = -1;
	}

	Item.m_Date = std::time(nullptr);
	Item.m_Failed = false;
	m_vGhosts.push_back(Item);
	SortGhostlist();
}

void CGhost::DeleteGhostItem(int Index)
{
	if(m_vGhosts[Index].HasFile())
		Storage()->RemoveFile(m_vGhosts[Index].m_aFilename, IStorage::TYPE_SAVE);
	m_vGhosts.erase(m_vGhosts.begin() + Index);
}

void CGhost::SortGhostlist()
{
	if(g_Config.m_GhSort == GHOST_SORT_NAME)
		std::stable_sort(m_vGhosts.begin(), m_vGhosts.end(), [](const CGhostListItem &Left, const CGhostListItem &Right) {
			return g_Config.m_GhSortOrder ? (str_comp(Left.m_aPlayer, Right.m_aPlayer) > 0) : (str_comp(Left.m_aPlayer, Right.m_aPlayer) < 0);
		});
	else if(g_Config.m_GhSort == GHOST_SORT_TIME)
		std::stable_sort(m_vGhosts.begin(), m_vGhosts.end(), [](const CGhostListItem &Left, const CGhostListItem &Right) {
			return g_Config.m_GhSortOrder ? (Left.m_Time > Right.m_Time) : (Left.m_Time < Right.m_Time);
		});
	else if(g_Config.m_GhSort == GHOST_SORT_DATE)
		std::stable_sort(m_vGhosts.begin(), m_vGhosts.end(), [](const CGhostListItem &Left, const CGhostListItem &Right) {
			return g_Config.m_GhSortOrder ? (Left.m_Date > Right.m_Date) : (Left.m_Date < Right.m_Date);
		});
}

void CGhost::ConGPlay(IConsole::IResult *pResult, void *pUserData)
{
	CGhost *pGhost = (CGhost *)pUserData;
	pGhost->StartRender(pGhost->Sessions()->PredGameTick(pGhost->Sessions()->FocusedSessionId(), pGhost->GameClient()->ActiveConnection()));
}

void CGhost::OnConsoleInit()
{
	m_pGhostLoader = Kernel()->RequestInterface<IGhostLoader>();
	m_pGhostRecorder = Kernel()->RequestInterface<IGhostRecorder>();

	Console()->Register("gplay", "", CFGFLAG_CLIENT, ConGPlay, this, "Start playback of ghosts");
}

void CGhost::OnMessage(int MsgType, void *pRawMsg)
{
	// check for messages from server
	if(MsgType == NETMSGTYPE_SV_KILLMSG)
	{
		CNetMsg_Sv_KillMsg *pMsg = (CNetMsg_Sv_KillMsg *)pRawMsg;
		if(pMsg->m_Victim == GameClient()->Snap().m_LocalClientId)
		{
			if(m_Recording)
				StopRecord();
			StopRender();
			m_LastDeathTick = Sessions()->GameTick(Sessions()->FocusedSessionId(), GameClient()->ActiveConnection());
		}
	}
	else if(MsgType == NETMSGTYPE_SV_KILLMSGTEAM)
	{
		CNetMsg_Sv_KillMsgTeam *pMsg = (CNetMsg_Sv_KillMsgTeam *)pRawMsg;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(GameClient()->FocusedTeams().Team(i) == pMsg->m_Team && i == GameClient()->Snap().m_LocalClientId)
			{
				if(m_Recording)
					StopRecord();
				StopRender();
				m_LastDeathTick = Sessions()->GameTick(Sessions()->FocusedSessionId(), GameClient()->ActiveConnection());
			}
		}
	}
	else if(MsgType == NETMSGTYPE_SV_CHAT)
	{
		CNetMsg_Sv_Chat *pMsg = (CNetMsg_Sv_Chat *)pRawMsg;
		if(pMsg->m_ClientId == -1 && m_Recording)
		{
			char aName[MAX_NAME_LENGTH];
			int Time = CRaceHelper::TimeFromFinishMessage(pMsg->m_pMessage, aName, sizeof(aName));
			if(Time > 0 && GameClient()->Snap().m_LocalClientId >= 0 && str_comp(aName, GameClient()->m_aClients[GameClient()->Snap().m_LocalClientId].m_aName) == 0)
			{
				if(m_Recording)
					StopRecord(Time);
				StopRender();
			}
		}
	}
	else if(MsgType == NETMSGTYPE_SV_RACEFINISH)
	{
		CNetMsg_Sv_RaceFinish *pMsg = (CNetMsg_Sv_RaceFinish *)pRawMsg;
		if(m_Recording && pMsg->m_ClientId == GameClient()->Snap().m_LocalClientId)
		{
			if(m_Recording)
				StopRecord(pMsg->m_Time);
			StopRender();
		}
	}
}

void CGhost::OnReset()
{
	StopRecord();
	StopRender();
	m_LastDeathTick = -1;
}

void CGhost::OnShutdown()
{
	OnReset();
	UnloadAll();
}

void CGhost::OnMapLoad()
{
	OnReset();
	UnloadAll();
	GhostlistPopulate();
	m_AllowRestart = false;
}
