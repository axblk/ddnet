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
		m_Time = CalculateOnlineTime(State, Time, UsePredictedTime);
}

void CEnvelopeState::EnvelopeEval(int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels) const
{
	using namespace std::chrono;

	if(!m_pEnvelopePoints || EnvelopeIndex < 0)
		return;

	const std::vector<const CMapItemEnvelope *> &vpEnvelopes = m_pEnvelopePoints->Envelopes();
	if(EnvelopeIndex >= (int)vpEnvelopes.size())
		return;

	const CMapItemEnvelope *pEnvelope = vpEnvelopes[EnvelopeIndex];
	if(pEnvelope->m_Channels <= 0)
		return;
	Channels = std::min({Channels, (size_t)pEnvelope->m_Channels, (size_t)CEnvPoint::MAX_CHANNELS});

	m_pEnvelopePoints->SetPointsRange(pEnvelope->m_StartPoint, pEnvelope->m_NumPoints);
	if(m_pEnvelopePoints->NumPoints() == 0)
		return;

	// offline rendering (like menu background) relies on local time
	const nanoseconds Time = m_OnlineOnly ? m_Time : time_get_nanoseconds();

	CRenderMap::RenderEvalEnvelope(m_pEnvelopePoints.get(), Time + milliseconds(TimeOffsetMillis), Result, Channels);
}
