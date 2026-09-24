#ifndef GAME_MAP_RENDER_MAP_H
#define GAME_MAP_RENDER_MAP_H

#include <base/color.h>

#include <game/map/render_interfaces.h>
#include <game/mapitems.h>

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

enum
{
	OVERLAYRENDERFLAG_TEXT = 1,
	OVERLAYRENDERFLAG_EDITOR = 2,
};

/**
 * A rectangle in world coordinates that everything it belongs to stays inside,
 * so it can be dropped when the screen does not touch it.
 */
class CClipRegion
{
public:
	CClipRegion() = default;
	CClipRegion(float X, float Y, float Width, float Height) :
		m_X(X), m_Y(Y), m_Width(Width), m_Height(Height) {}

	float m_X;
	float m_Y;
	float m_Width;
	float m_Height;
};

class IEnvelopePointAccess
{
public:
	virtual ~IEnvelopePointAccess() = default;
	virtual int NumPoints() const = 0;
	virtual const CEnvPoint *GetPoint(int Index) const = 0;
	virtual const CEnvPointBezier *GetBezier(int Index) const = 0;
	int FindPointIndex(CFixedTime Time) const;
};

class CMapBasedEnvelopePointAccess : public IEnvelopePointAccess
{
	std::vector<const CMapItemEnvelope *> m_vpEnvelopes;
	int m_StartPoint;
	int m_NumPoints;
	int m_NumPointsMax;
	CEnvPoint *m_pPoints;
	CEnvPointBezier *m_pPointsBezier;
	CEnvPointBezier_upstream *m_pPointsBezierUpstream;

public:
	CMapBasedEnvelopePointAccess(class IMap *pMap);
	const std::vector<const CMapItemEnvelope *> &Envelopes() const;
	void SetPointsRange(int StartPoint, int NumPoints);
	int StartPoint() const;
	int NumPoints() const override;
	int NumPointsMax() const;
	const CEnvPoint *GetPoint(int Index) const override;
	const CEnvPointBezier *GetBezier(int Index) const override;
};

class IGraphics;
class ITextRender;

class CTuneColorMapper
{
public:
	CTuneColorMapper();
	uint8_t TuneNumberToColorIndex(uint8_t TuneNumber);
	ColorRGBA TuneColorIndexToColor(uint8_t TuneColorIndex) const;
	void Reset();

private:
	std::array<uint8_t, 255> m_aTuneNumberToColorIndex;
	uint8_t m_NextTuneNumberIndex = 0;
};

class CRenderMap
{
	IGraphics *m_pGraphics;
	ITextRender *m_pTextRender;

public:
	void Init(IGraphics *pGraphics, ITextRender *pTextRender);
	IGraphics *Graphics() { return m_pGraphics; }
	ITextRender *TextRender() { return m_pTextRender; }

	// map render methods (render_map.cpp)
	static void RenderEvalEnvelope(const IEnvelopePointAccess *pPoints, std::chrono::nanoseconds TimeNanos, ColorRGBA &Result, size_t Channels);
	void RenderTile(int x, int y, unsigned char Index, float Scale, ColorRGBA Color);

	// DDRace
	void RenderTeleOverlay(const CTeleTile *pTele, int w, int h, float Scale, int OverlayRenderFlags, float Alpha = 1.0f);
	/**
	 * Draws the arrow of a single speedup tile, turned by the given angle in
	 * degrees.
	 *
	 * The arrow is a sprite of the client's own sheet, which map rendering
	 * knows nothing about, so whoever draws the overlay draws the arrow.
	 */
	using FRenderSpeedupArrow = std::function<void(float X, float Y, float AngleDegrees, float Alpha)>;

	void RenderSpeedupOverlay(const CSpeedupTile *pSpeedup, int w, int h, float Scale, int OverlayRenderFlags, const FRenderSpeedupArrow &pfnRenderArrow, float Alpha = 1.0f);
	void RenderSwitchOverlay(const CSwitchTile *pSwitch, int w, int h, float Scale, int OverlayRenderFlags, float Alpha = 1.0f);
	void RenderTuneOverlay(const CTuneTile *pTune, int w, int h, float Scale, int OverlayRenderFlags, float Alpha = 1.0f);

	void RenderDebugClip(float ClipX, float ClipY, float ClipW, float ClipH, ColorRGBA Color, float Zoom, const char *pLabel);

private:
	// RenderTile is called for every tile that is on the screen
	template<typename T, typename FRenderTile>
	void RenderOverlay(const T *pTiles, int w, int h, float Scale, const FRenderTile &RenderTile, float Alpha);
};

#endif
