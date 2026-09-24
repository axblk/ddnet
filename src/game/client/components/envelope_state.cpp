#include "envelope_state.h"

#include <base/time.h>

#include <engine/map.h>

#include <chrono>

using namespace std::chrono_literals;

CEnvelopeState::CEnvelopeState(IMap *pMap, bool OnlineOnly) :
	m_OnlineOnly(OnlineOnly),
	m_Time(std::chrono::nanoseconds::zero())
{
	m_pEnvelopePoints = std::make_shared<CMapBasedEnvelopePointAccess>(pMap);
}

void CEnvelopeState::SetOnlineTime(const CGameState &State, const CGameTickInfo &Time, bool UsePredictedTime)
{
	if(m_OnlineOnly)
	{
		const std::chrono::nanoseconds NewTime = CalculateOnlineTime(State, Time, UsePredictedTime);
		if(NewTime != m_Time)
		{
			m_Time = NewTime;
			m_vCache.clear();
		}
	}
}

void CEnvelopeState::EnvelopeEval(int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels) const
{
	using namespace std::chrono;

	if(m_OnlineOnly && EnvelopeIndex >= 0)
	{
		for(const SCacheEntry &Entry : m_vCache)
		{
			if(Entry.m_TimeOffsetMillis == TimeOffsetMillis && Entry.m_EnvelopeIndex == EnvelopeIndex && Entry.m_RequestedChannels == Channels)
			{
				if(Entry.m_ResultChannels >= 1)
					Result.r = Entry.m_Result.r;
				if(Entry.m_ResultChannels >= 2)
					Result.g = Entry.m_Result.g;
				if(Entry.m_ResultChannels >= 3)
					Result.b = Entry.m_Result.b;
				if(Entry.m_ResultChannels >= 4)
					Result.a = Entry.m_Result.a;
				return;
			}
		}
	}

	if(!m_pEnvelopePoints || EnvelopeIndex < 0)
		return;

	const std::vector<const CMapItemEnvelope *> &vpEnvelopes = m_pEnvelopePoints->Envelopes();
	if(EnvelopeIndex >= (int)vpEnvelopes.size())
		return;

	const CMapItemEnvelope *pEnvelope = vpEnvelopes[EnvelopeIndex];
	if(pEnvelope->m_Channels <= 0)
		return;
	const size_t RequestedChannels = Channels;
	Channels = std::min({Channels, (size_t)pEnvelope->m_Channels, (size_t)CEnvPoint::MAX_CHANNELS});

	m_pEnvelopePoints->SetPointsRange(pEnvelope->m_StartPoint, pEnvelope->m_NumPoints);
	if(m_pEnvelopePoints->NumPoints() == 0)
		return;

	// offline rendering (like menu background) relies on local time
	const nanoseconds Time = m_OnlineOnly ? m_Time : time_get_nanoseconds();

	CRenderMap::RenderEvalEnvelope(m_pEnvelopePoints.get(), Time + milliseconds(TimeOffsetMillis), Result, Channels);
	if(m_OnlineOnly)
		m_vCache.push_back({TimeOffsetMillis, EnvelopeIndex, RequestedChannels, Channels, Result});
}
