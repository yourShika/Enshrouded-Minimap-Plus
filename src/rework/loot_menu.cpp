#include "pch.h"

#include "loot_menu.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "game_input.h"

namespace LootMenu
{
    using namespace EmbervaleLoot;

    // ================================================================== MenuCore

    void MenuCore::Reset()
    {
        *this = MenuCore{};
    }

    void MenuCore::Open(std::uint32_t now)
    {
        m_open = true;
        // Knobs start where they are: no slide on opening.
        for (int r = 0; r < kRowCount; ++r)
        {
            const float target = DisplayedOn(r, now) ? 1.0f : 0.0f;
            m_knobFrom[r] = m_knobTo[r] = target;
            m_knobStart[r] = now - 10u * kKnobSlideMs;
        }
    }

    void MenuCore::HandleEdges(const std::uint64_t (&edges)[4], std::uint32_t openVk, std::uint32_t now, bool canOpen, LootShared* shared)
    {
        using GameInput::EdgeTest;
        if (openVk != 0 && EdgeTest(edges, openVk))
        {
            if (m_open)
                Close();
            else if (canOpen)
                Open(now);
            return;
        }
        if (!m_open)
            return;
        if (EdgeTest(edges, VK_ESCAPE))
        {
            Close();
            return;
        }
        if (EdgeTest(edges, VK_UP) || EdgeTest(edges, VK_NUMPAD8))
            m_selected = (m_selected + kRowCount - 1) % kRowCount;
        if (EdgeTest(edges, VK_DOWN) || EdgeTest(edges, VK_NUMPAD2))
            m_selected = (m_selected + 1) % kRowCount;
        if (EdgeTest(edges, VK_SPACE) || EdgeTest(edges, VK_RETURN) || EdgeTest(edges, VK_NUMPAD5))
            Toggle(m_selected, now, shared);
        for (int r = 0; r < kRowCount; ++r)
            if (EdgeTest(edges, static_cast<std::uint32_t>('1' + r)))
                Toggle(r, now, shared);
    }

    void MenuCore::Tick(std::uint32_t now, bool cursorVisible, bool hasPlayer, bool focusLost)
    {
        if (m_open && (cursorVisible || !hasPlayer || focusLost))
            Close();
        for (int r = 0; r < kRowCount; ++r)
        {
            Pending& p = m_pending[r];
            if (p.active && (static_cast<LONG>(m_snap.acked[r] - p.target) >= 0 || now - p.start >= kPendingTimeoutMs))
                p.active = false;
            const float target = DisplayedOn(r, now) ? 1.0f : 0.0f;
            if (target != m_knobTo[r])
            {
                m_knobFrom[r] = KnobAt(r, now);
                m_knobTo[r] = target;
                m_knobStart[r] = now;
            }
        }
    }

    void MenuCore::ReadShared(const LootShared* shared, std::uint32_t now)
    {
        m_snap.everRead = true;
        m_snap.readAt = now;
        m_snap.ready = false;
        if (!IsReady(shared))
            return;
        Snapshot s = m_snap;
        // loot_mod writes the masks, then the acks, then bumps stateSeq (all interlocked). The
        // acks are read first (volatile loads keep their order; x86 loads are not reordered with
        // each other), so an ack seen here comes with the enabled mask written before it and the
        // pending row never falls back to the old state. stateSeq unchanged across the reads
        // means one consistent publish; three tries, then the last read is used.
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            const LONG seq1 = shared->stateSeq;
            for (int r = 0; r < kRowCount; ++r)
                s.acked[r] = shared->ackedRequests[r];
            s.heartbeat = shared->lootHeartbeat;
            s.enabled = shared->enabledMask;
            s.available = shared->availableMask;
            s.effective = shared->effectiveMask;
            s.reasons = shared->reasons;
            s.mode = shared->mode;
            if (shared->stateSeq == seq1)
                break;
        }
        // Any process in the session can open a Local\ mapping: validate everything.
        for (int r = 0; r < kRowCount; ++r)
            if (static_cast<std::uint32_t>(RowReason(s.reasons, r)) > static_cast<std::uint32_t>(kReasonLast))
                return;
        if ((static_cast<std::uint32_t>(s.reasons) >> 16) != 0 || s.mode < kModeUnknown || s.mode > kModeClient)
            return;
        s.enabled &= kRowMask;
        s.available &= kRowMask;
        s.effective &= kRowMask;
        s.ready = true;
        m_snap = s;
    }

    bool MenuCore::LootMissing(std::uint32_t now) const
    {
        if (!m_snap.ready)
            return true;
        const std::int32_t age = static_cast<std::int32_t>(now - static_cast<std::uint32_t>(m_snap.heartbeat));
        return age > static_cast<std::int32_t>(kHeartbeatStaleMs) || age < -1000;
    }

    bool MenuCore::RowLocked(int row, std::uint32_t now, LONG* reason) const
    {
        *reason = kReasonOk;
        if (LootMissing(now))
            return true;
        *reason = RowReason(m_snap.reasons, row);
        if (*reason == kReasonOk && ((m_snap.available >> row) & 1) == 0)
            *reason = kReasonStarting;                   // not available without a reason: still arming
        return !ReasonAllowsEdit(static_cast<Reason>(*reason));
    }

    bool MenuCore::DisplayedOn(int row, std::uint32_t now) const
    {
        const Pending& p = m_pending[row];
        if (p.active && static_cast<LONG>(m_snap.acked[row] - p.target) < 0 && now - p.start < kPendingTimeoutMs)
            return p.state;
        return ((m_snap.enabled >> row) & 1) != 0;
    }

    float MenuCore::KnobAt(int row, std::uint32_t now) const
    {
        const float t = static_cast<float>(now - m_knobStart[row]) / static_cast<float>(kKnobSlideMs);
        const float c = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        const float smooth = c * c * (3.0f - 2.0f * c);
        return m_knobFrom[row] + (m_knobTo[row] - m_knobFrom[row]) * smooth;
    }

    bool MenuCore::Toggle(int row, std::uint32_t now, LootShared* shared)
    {
        if (row < 0 || row >= kRowCount)
            return false;
        LONG reason = kReasonOk;
        if (RowLocked(row, now, &reason) || !IsReady(shared))
        {
            m_flashAt[row] = now;
            m_flashSet[row] = true;
            return false;
        }
        const bool state = !DisplayedOn(row, now);
        const LONG target = InterlockedIncrement(&shared->toggleRequests[row]);
        m_pending[row] = Pending{ true, target, state, now };
        return true;
    }

    RowView MenuCore::Row(int row, std::uint32_t now) const
    {
        RowView v;
        if (row < 0 || row >= kRowCount)
            return v;
        v.flash = m_flashSet[row] && now - m_flashAt[row] < kFlashMs;
        if (LootMissing(now))
        {
            v.locked = true;
            v.showPill = false;
            v.reasonLabel = MenuLabels::kStateMissing;
            return v;
        }
        LONG reason = kReasonOk;
        v.locked = RowLocked(row, now, &reason);
        v.showPill = true;
        v.on = DisplayedOn(row, now);
        v.knob = KnobAt(row, now);
        switch (reason)
        {
        case kReasonOk: break;
        case kReasonClient: v.reasonLabel = MenuLabels::kStateClient; break;
        case kReasonSiteFailed: v.reasonLabel = MenuLabels::kStateError; break;
        case kReasonConflict: v.reasonLabel = MenuLabels::kStateConflict; break;
        case kReasonUnsafe: v.reasonLabel = MenuLabels::kStateUnsafe; break;
        case kReasonNoLocalPlayer: v.reasonLabel = MenuLabels::kStateNoPlayer; break;
        case kReasonWaiting: v.reasonLabel = MenuLabels::kStateWaiting; break;
        case kReasonRestart: v.reasonLabel = MenuLabels::kStateRestart; break;
        case kReasonStarting:
        default: v.reasonLabel = MenuLabels::kStateStarting; break;
        }
        if (v.locked)
            return v;
        v.pending = m_pending[row].active && static_cast<LONG>(m_snap.acked[row] - m_pending[row].target) < 0 &&
            now - m_pending[row].start < kPendingTimeoutMs;
        v.stateLabel = v.on ? MenuLabels::kStateOn : MenuLabels::kStateOff;
        if (row == kRowMinedDrops)
        {
            LONG groundReason = kReasonOk;
            if (!RowLocked(kRowGround, now, &groundReason) && DisplayedOn(kRowGround, now))
                v.stateLabel = MenuLabels::kStateIncluded;   // "everything from the ground" includes own drops
        }
        return v;
    }

    std::uint16_t MenuCore::ModeLabel(std::uint32_t now) const
    {
        if (LootMissing(now))
            return MenuLabels::kModeUnknown;
        switch (m_snap.mode)
        {
        case kModeSolo: return MenuLabels::kModeSolo;
        case kModeHost: return MenuLabels::kModeHost;
        case kModeClient: return MenuLabels::kModeClient;
        default: return MenuLabels::kModeUnknown;
        }
    }

    // ================================================================== layout

    namespace
    {
        // Panel geometry in 1080p units (docs/loot-menu.md 4.3).
        constexpr float kPanelW = 560.0f, kPanelH = 330.0f;
        constexpr float kRadius = 10.0f, kBorder = 2.0f, kShadow = 8.0f;
        constexpr float kMargin = 32.0f, kMinimapGap = 16.0f;
        constexpr float kTextLeft = 22.0f;
        constexpr float kTitleY = 29.0f, kTitleRuleY = 54.0f, kModeY = 67.0f;
        constexpr float kRowsTop = 80.0f, kRowH = 52.0f;
        constexpr float kFooterRuleY = 292.0f, kFooterY = 310.0f;
        constexpr float kPillHalfW = 22.0f, kPillHalfH = 11.0f, kPillRight = 20.0f;
        constexpr float kRowTextLeft = 48.0f;
        constexpr float kLockedAlpha = 0.45f;

        struct Rgb { float r, g, b; };
        constexpr Rgb Srgb(int r, int g, int b) { return Rgb{ r / 255.0f, g / 255.0f, b / 255.0f }; }
        constexpr Rgb kParchment = Srgb(236, 218, 176);
        constexpr Rgb kBorderInk = Srgb(120, 88, 50);
        constexpr Rgb kInk = Srgb(46, 26, 12);
        constexpr Rgb kMuted = Srgb(96, 73, 46);
        constexpr Rgb kGold = Srgb(178, 140, 88);
        constexpr Rgb kBand = Srgb(200, 170, 115);
        constexpr Rgb kPillOn = Srgb(74, 110, 52);
        constexpr Rgb kPillOff = Srgb(150, 130, 104);
        constexpr Rgb kPillLocked = Srgb(156, 150, 140);
        constexpr Rgb kWarn = Srgb(140, 52, 26);
        constexpr Rgb kFlash = Srgb(196, 64, 18);

        float Round(float v) { return std::floor(v + 0.5f); }

        class FrameBuilder
        {
        public:
            FrameBuilder(MenuFrame& out, const MenuLabels::LabelSet* labels, float scale, float x0, float y0)
                : m_out(out), m_labels(labels), m_s(scale), m_x0(x0), m_y0(y0)
            {
                m_k = labels != nullptr && labels->scale > 0.0f ? scale / labels->scale : 1.0f;
                m_pixelExact = std::fabs(m_k - 1.0f) < 1e-4f;
            }

            float X(float u) const { return m_x0 + u * m_s; }
            float Y(float u) const { return m_y0 + u * m_s; }
            float S(float u) const { return u * m_s; }

            MenuSprite* Add(std::uint32_t mode)
            {
                if (m_out.count >= kMaxMenuSprites)
                {
                    m_out.truncated = true;
                    return nullptr;
                }
                MenuSprite& sprite = m_out.sprites[m_out.count++];
                sprite = MenuSprite{};
                sprite.mode = mode;
                return &sprite;
            }

            // Rounded box in px (centre and half extents).
            void Box(float cx, float cy, float hw, float hh, float radius, Rgb fill, float fillA,
                float borderW = 0.0f, Rgb border = Rgb{}, float borderA = 0.0f, float shadow = 0.0f, float shadowA = 0.0f, float grain = 0.0f)
            {
                MenuSprite* s = Add(kModePanel);
                if (s == nullptr)
                    return;
                const float margin = shadow > 0.0f ? shadow * 1.6f + 2.0f : 1.5f;
                s->rect[0] = cx; s->rect[1] = cy; s->rect[2] = hw + margin; s->rect[3] = hh + margin;
                s->uv[0] = hw; s->uv[1] = hh; s->uv[2] = radius; s->uv[3] = borderW;
                s->color[0] = fill.r; s->color[1] = fill.g; s->color[2] = fill.b; s->color[3] = fillA;
                s->color2[0] = border.r; s->color2[1] = border.g; s->color2[2] = border.b; s->color2[3] = borderA;
                s->misc2x = grain; s->misc2z = shadow; s->misc2w = shadowA;
            }

            void Pill(float cx, float cy, float knob, Rgb track, float alpha)
            {
                MenuSprite* s = Add(kModePill);
                if (s == nullptr)
                    return;
                const float hw = S(kPillHalfW), hh = S(kPillHalfH);
                s->rect[0] = cx; s->rect[1] = cy; s->rect[2] = hw + 2.0f; s->rect[3] = hh + 2.0f;
                s->uv[0] = knob; s->uv[1] = hw; s->uv[2] = hh; s->uv[3] = (std::max)(1.0f, S(1.2f));
                s->color[0] = track.r; s->color[1] = track.g; s->color[2] = track.b; s->color[3] = alpha;
                s->color2[0] = kInk.r; s->color2[1] = kInk.g; s->color2[2] = kInk.b; s->color2[3] = 0.55f;
            }

            void Chevron(float cx, float cy, float rotation, Rgb color, float alpha)
            {
                MenuSprite* s = Add(kModeChevron);
                if (s == nullptr)
                    return;
                const float arm = S(3.6f), stroke = (std::max)(1.2f, S(1.5f));
                s->rect[0] = cx; s->rect[1] = cy; s->rect[2] = s->rect[3] = arm + stroke + 2.0f;
                s->rotation = rotation;
                s->uv[0] = arm; s->uv[1] = stroke;
                s->color[0] = color.r; s->color[1] = color.g; s->color[2] = color.b; s->color[3] = alpha;
            }

            bool HasLabel(std::uint16_t id) const
            {
                return m_labels != nullptr && id < MenuLabels::kLabelCount && m_labels->rects[id].present;
            }

            // Ink width of a label in px (0 without labels).
            float InkWidth(std::uint16_t id) const
            {
                if (!HasLabel(id))
                    return 0.0f;
                const MenuLabels::LabelRect& r = m_labels->rects[id];
                return static_cast<float>(r.inkRight + 1 - r.inkLeft) * m_k;
            }

            enum Align { kLeft, kRight, kCentre };

            // Places a label strip. x is the ink's left edge (kLeft), right edge (kRight) or centre
            // (kCentre); cy is the strip's vertical centre (inkCentre: the ink's).
            void Text(std::uint16_t id, float x, float cy, Align align, Rgb color, float alpha, bool inkCentre = false)
            {
                if (!HasLabel(id))
                    return;
                const MenuLabels::LabelRect& r = m_labels->rects[id];
                const float w = r.w * m_k, h = r.h * m_k;
                float left = align == kLeft ? x - r.inkLeft * m_k
                    : align == kRight ? x - (r.inkRight + 1) * m_k
                    : x - (r.inkLeft + r.inkRight + 1) * 0.5f * m_k;
                float top = inkCentre ? cy - (r.inkTop + r.inkBottom + 1) * 0.5f * m_k : cy - 0.5f * h;
                if (m_pixelExact)
                {
                    left = Round(left);
                    top = Round(top);
                }
                MenuSprite* s = Add(kModeText);
                if (s == nullptr)
                    return;
                s->text = true;
                s->rect[0] = left + 0.5f * w; s->rect[1] = top + 0.5f * h; s->rect[2] = 0.5f * w; s->rect[3] = 0.5f * h;
                const float aw = static_cast<float>(m_labels->atlasWidth), ah = static_cast<float>(m_labels->atlasHeight);
                s->uv[0] = r.x / aw; s->uv[1] = r.y / ah; s->uv[2] = (r.x + r.w) / aw; s->uv[3] = (r.y + r.h) / ah;
                s->color[0] = color.r; s->color[1] = color.g; s->color[2] = color.b; s->color[3] = alpha;
                ++m_out.textSprites;
            }

        private:
            MenuFrame& m_out;
            const MenuLabels::LabelSet* m_labels;
            float m_s, m_x0, m_y0, m_k = 1.0f;
            bool m_pixelExact = true;
        };
    }

    void PanelPlacement(const MenuViewport& vp, float& scale, float& x0, float& y0, float& x1, float& y1)
    {
        const float width = static_cast<float>(vp.width), height = static_cast<float>(vp.height);
        float s = MenuLabels::ScaleForHeight(vp.height);
        const float fitW = width / (kPanelW + 2.0f * kMargin);   // very narrow windows
        const float fitH = height / (kPanelH + 2.0f * kMargin);
        s = (std::min)(s, (std::min)(fitW, fitH));
        if (s <= 0.0f)
            s = 0.1f;
        const float pw = Round(kPanelW * s), ph = Round(kPanelH * s), m = kMargin * s;
        float x = vp.placeRight ? width - m - pw : m;
        float y = (height - ph) * 0.5f;
        const auto overlaps = [&](float px, float py)
        {
            return vp.minimapVisible && vp.mapX1 > vp.mapX0 && vp.mapY1 > vp.mapY0 &&
                px < vp.mapX1 && px + pw > vp.mapX0 && py < vp.mapY1 && py + ph > vp.mapY0;
        };
        if (overlaps(x, y))
            y = vp.placeBottom ? vp.mapY0 - kMinimapGap * s - ph : vp.mapY1 + kMinimapGap * s;
        y = (std::max)(m, (std::min)(y, height - m - ph));
        if (overlaps(x, y))                               // still overlapping after the clamp: try the other side
        {
            const float other = vp.placeRight ? m : width - m - pw;
            if (!overlaps(other, y))
                x = other;
        }
        scale = s;
        x0 = Round(x);
        y0 = Round(y);
        x1 = x0 + pw;
        y1 = y0 + ph;
    }

    bool BuildFrame(const MenuCore& core, const MenuViewport& vp, MenuFrame& out)
    {
        out.count = 0;
        out.truncated = false;
        out.textSprites = 0;
        out.labelVersion = vp.labels != nullptr ? vp.labels->version : 0;
        if (vp.width < 64 || vp.height < 64 || vp.width > 16384 || vp.height > 16384)
            return false;

        float s = 1.0f, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        out.scale = s;
        out.panelX0 = x0; out.panelY0 = y0; out.panelX1 = x1; out.panelY1 = y1;
        FrameBuilder b(out, vp.labels, s, x0, y0);
        const std::uint32_t now = vp.nowMs;
        const float pw = x1 - x0, ph = y1 - y0;
        const float shadow = b.S(kShadow);
        out.boundsX0 = x0 - shadow * 1.6f - 2.0f;
        out.boundsY0 = y0 - shadow * 1.6f - 2.0f;
        out.boundsX1 = x1 + shadow * 1.6f + 2.0f;
        out.boundsY1 = y1 + shadow * 1.6f + 2.0f;

        // Panel: parchment with border, drop shadow and grain.
        b.Box(x0 + 0.5f * pw, y0 + 0.5f * ph, 0.5f * pw, 0.5f * ph, b.S(kRadius), kParchment, 0.96f,
            (std::max)(1.0f, b.S(kBorder)), kBorderInk, 1.0f, shadow, 0.42f, 1.0f);

        // Title, rule, mode line.
        b.Text(MenuLabels::kTitle, b.X(kTextLeft), b.Y(kTitleY), FrameBuilder::kLeft, kInk, 1.0f);
        const float ruleH = (std::max)(0.5f, b.S(0.75f));
        b.Box(b.X(kPanelW * 0.5f), b.Y(kTitleRuleY), b.S(kPanelW * 0.5f - 16.0f), ruleH, ruleH, kGold, 0.95f);
        b.Text(core.ModeLabel(now), b.X(kTextLeft), b.Y(kModeY), FrameBuilder::kLeft, kMuted, 1.0f);

        // Rows.
        const std::uint16_t rowLabels[4] = { MenuLabels::kRowLabel0, MenuLabels::kRowLabel1, MenuLabels::kRowLabel2, MenuLabels::kRowLabel3 };
        const std::uint16_t rowSubs[4] = { MenuLabels::kRowSub0, MenuLabels::kRowSub1, MenuLabels::kRowSub2, MenuLabels::kRowSub3 };
        const std::uint16_t digits[4] = { MenuLabels::kDigit1, MenuLabels::kDigit2, MenuLabels::kDigit3, MenuLabels::kDigit4 };
        for (int r = 0; r < kRowCount; ++r)
        {
            const RowView v = core.Row(r, now);
            const float top = kRowsTop + kRowH * static_cast<float>(r);
            const float a = v.locked ? kLockedAlpha : 1.0f;
            if (r == core.Selected())
                b.Box(b.X(kPanelW * 0.5f), b.Y(top + kRowH * 0.5f), b.S(kPanelW * 0.5f - 8.0f), b.S(kRowH * 0.5f - 2.0f), b.S(7.0f), kBand, 0.45f);

            // Number badge: the direct key for this row (shown only with keyboard digits).
            const bool digitsWork = core.Input() == InputKind::Subclass;
            if (digitsWork)
            {
                b.Box(b.X(31.0f), b.Y(top + 17.0f), b.S(9.0f), b.S(9.0f), b.S(4.0f), kGold, 0.30f * a,
                    (std::max)(1.0f, b.S(1.0f)), kMuted, 0.75f * a);
                b.Text(digits[r], b.X(31.0f), b.Y(top + 17.0f), FrameBuilder::kCentre, kInk, a, true);
            }
            const float textLeft = digitsWork ? kRowTextLeft : kTextLeft + 4.0f;
            b.Text(rowLabels[r], b.X(textLeft), b.Y(top + 17.0f), FrameBuilder::kLeft, kInk, a);
            if (v.reasonLabel != MenuLabels::kNoLabel)
                b.Text(v.reasonLabel, b.X(textLeft), b.Y(top + 37.0f), FrameBuilder::kLeft, v.flash ? kFlash : kWarn, v.flash ? 1.0f : 0.92f);
            else
                b.Text(rowSubs[r], b.X(textLeft), b.Y(top + 37.0f), FrameBuilder::kLeft, kMuted, 1.0f);

            const float pillX = b.X(kPanelW - kPillRight - kPillHalfW), pillY = b.Y(top + kRowH * 0.5f);
            if (v.showPill)
                b.Pill(pillX, pillY, v.knob, v.locked ? kPillLocked : (v.on ? kPillOn : kPillOff), a);
            if (!v.locked && v.stateLabel != MenuLabels::kNoLabel)
                b.Text(v.stateLabel, b.X(kPanelW - kPillRight - 2.0f * kPillHalfW - 10.0f), pillY + b.S(1.0f), FrameBuilder::kRight,
                    v.stateLabel == MenuLabels::kStateIncluded ? kMuted : kInk, 1.0f);
        }

        // Footer: rule, then the key hints left to right; gaps shrink (and the last hint goes)
        // when the text does not fit.
        b.Box(b.X(kPanelW * 0.5f), b.Y(kFooterRuleY), b.S(kPanelW * 0.5f - 16.0f), (std::max)(0.5f, b.S(0.6f)), (std::max)(0.5f, b.S(0.6f)), kGold, 0.6f);
        const bool fallback = core.Input() == InputKind::Fallback;
        struct Segment { std::uint16_t id; bool chevrons; };
        Segment segments[4];
        int segmentCount = 0;
        segments[segmentCount++] = Segment{ MenuLabels::kFooterClose, false };
        if (fallback)
        {
            segments[segmentCount++] = Segment{ MenuLabels::kFooterNumSelect, false };
            segments[segmentCount++] = Segment{ MenuLabels::kFooterNumToggle, false };
        }
        else
        {
            segments[segmentCount++] = Segment{ MenuLabels::kFooterSelect, true };
            segments[segmentCount++] = Segment{ MenuLabels::kFooterToggle, false };
            segments[segmentCount++] = Segment{ MenuLabels::kFooterDirect, false };
        }
        const float chevronW = b.S(24.0f);
        const float available = b.S(kPanelW - 2.0f * kTextLeft);
        float gap = b.S(18.0f);
        for (;;)
        {
            float total = 0.0f;
            for (int i = 0; i < segmentCount; ++i)
                total += b.InkWidth(segments[i].id) + (segments[i].chevrons ? chevronW : 0.0f);
            total += gap * static_cast<float>(segmentCount - 1);
            if (total <= available || segmentCount <= 1)
                break;
            if (gap > b.S(10.0f))
                gap = b.S(10.0f);
            else
                --segmentCount;
        }
        float x = b.X(kTextLeft);
        const float fy = b.Y(kFooterY);
        for (int i = 0; i < segmentCount; ++i)
        {
            if (segments[i].chevrons)
            {
                b.Chevron(x + b.S(4.5f), fy + b.S(0.5f), -1.5707963f, kMuted, 1.0f);   // up
                b.Chevron(x + b.S(13.5f), fy + b.S(0.5f), 1.5707963f, kMuted, 1.0f);   // down
                x += chevronW;
            }
            b.Text(segments[i].id, x, fy, FrameBuilder::kLeft, kMuted, 1.0f);
            x += b.InkWidth(segments[i].id) + gap;
        }
        return out.count > 0;
    }

    // ================================================================== keys

    std::uint32_t ParseKeyName(const char* name)
    {
        if (name == nullptr)
            return 0;
        std::string n;
        for (const char* p = name; *p != '\0' && n.size() < 32; ++p)
        {
            char ch = *p;
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>('a' + (ch - 'A'));
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))
                n.push_back(ch);
        }
        if (n.size() >= 2 && n.size() <= 3 && n[0] == 'f')
        {
            int number = 0;
            for (std::size_t i = 1; i < n.size(); ++i)
            {
                if (n[i] < '0' || n[i] > '9')
                    return 0;
                number = number * 10 + (n[i] - '0');
            }
            return number >= 1 && number <= 24 ? static_cast<std::uint32_t>(VK_F1 + number - 1) : 0;
        }
        if (n == "numpadmultiply" || n == "numpadstar" || n == "multiply" || n == "asterisk" || n == "star") return VK_MULTIPLY;
        if (n == "insert" || n == "ins") return VK_INSERT;
        if (n == "delete" || n == "del") return VK_DELETE;
        if (n == "home") return VK_HOME;
        if (n == "end") return VK_END;
        if (n == "pageup" || n == "pgup") return VK_PRIOR;
        if (n == "pagedown" || n == "pgdn") return VK_NEXT;
        if (n == "backspace") return VK_BACK;
        return 0;
    }

    std::uint32_t ResolveMenuKey(const char* name, std::uint32_t minimapToggleVk, bool* fellBack)
    {
        const std::uint32_t vk = ParseKeyName(name);
        const bool reject = vk == 0 || vk == VK_F1 || vk == VK_F12 || vk == VK_MULTIPLY || vk == minimapToggleVk;
        if (fellBack != nullptr)
            *fellBack = reject;
        if (!reject)
            return vk;
        return minimapToggleVk == VK_F9 ? static_cast<std::uint32_t>(VK_F8) : static_cast<std::uint32_t>(VK_F9);
    }

    // ================================================================== global instance

    namespace
    {
        LogSink g_log = nullptr;
        std::atomic<bool> g_initialized{ false };
        std::atomic<bool> g_shuttingDown{ false };
        std::atomic<std::uint32_t> g_openVk{ VK_F9 };
        std::atomic<bool> g_isOpen{ false };
        std::atomic<int> g_sharedUsers{ 0 };             // present/publish threads inside a shared access

        // present thread only
        MenuCore g_core;
        bool g_lastOpen = false;
        std::uint32_t g_lastPoll = 0;
        bool g_pollDown[256] = {};

        // loader thread only
        HANDLE g_mapping = nullptr;
        std::atomic<LootShared*> g_shared{ nullptr };
        std::uint32_t g_initTick = 0;
        std::uint32_t g_lastInstallTry = 0, g_lastOpenTry = 0, g_lastBakeTry = 0;
        bool g_installTried = false, g_openTried = false, g_bakeTried = false;
        GameInput::InstallResult g_installResult = GameInput::InstallResult::NoWindow;
        int g_bakeFailures = 0;
        std::string g_bakeError;
        bool g_summaryLogged = false, g_fallbackLogged = false, g_lateInstallLogged = false, g_sharedFailLogged = false;
        bool g_labelsFailedLogged = false;
        std::atomic<int> g_rendererState{ 0 };           // 0 pending, 1 ok, 2 failed

        // PublishWorld (either thread): try-lock
        std::atomic<bool> g_publishBusy{ false };
        std::uint32_t g_lastPublish = 0;
        int g_lastUi = -1;
        bool g_worldSeen = false;   // a player position was known once in this process (under g_publishBusy)
        bool g_sampleWritten = false;
        std::uint32_t g_lastSampleTick = 0;

        void Log(const std::string& line)
        {
            if (g_log == nullptr)
                return;
            try { g_log(line.c_str()); }
            catch (...) {}
        }

        struct SharedUse
        {
            LootShared* shared = nullptr;
            SharedUse()
            {
                g_sharedUsers.fetch_add(1);
                if (!g_shuttingDown.load())
                    shared = g_shared.load();
            }
            ~SharedUse() { g_sharedUsers.fetch_sub(1); }
        };

        std::string KeyName(std::uint32_t vk)
        {
            const std::wstring w = MenuLabels::KeyDisplayName(vk);
            std::string s;
            for (wchar_t c : w)
                s.push_back(c < 128 ? static_cast<char>(c) : '?');
            return s;
        }

        bool ForegroundIsOurs()
        {
            const HWND foreground = GetForegroundWindow();
            if (foreground == nullptr)
                return false;
            DWORD pid = 0;
            GetWindowThreadProcessId(foreground, &pid);
            return pid == GetCurrentProcessId();
        }

        // Fallback input: GetAsyncKeyState high-bit edges, <= 60 Hz, only while the game is in
        // front. Only the open key and the Numpad keys; nothing is swallowed.
        // Returns false when it polled and the game was not in front.
        bool PollFallback(std::uint32_t now, bool open, std::uint64_t (&edges)[4])
        {
            for (auto& e : edges)
                e = 0;
            if (now - g_lastPoll < 16)
                return true;
            g_lastPoll = now;
            const bool foreground = ForegroundIsOurs();
            const std::uint32_t keys[4] = { g_openVk.load(), VK_NUMPAD8, VK_NUMPAD2, VK_NUMPAD5 };
            const int count = open ? 4 : 1;
            for (int i = 0; i < 4; ++i)
            {
                const std::uint32_t vk = keys[i] & 0xFF;
                const bool down = foreground && i < count && (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
                if (down && !g_pollDown[vk])
                    GameInput::EdgeSet(edges, vk);
                g_pollDown[vk] = down;
            }
            return foreground;
        }

        void BakeLabels(std::uint32_t height)
        {
            std::string error;
            std::shared_ptr<MenuLabels::LabelSet> set = MenuLabels::Bake(height, g_openVk.load(), &error);
            if (set == nullptr)
            {
                ++g_bakeFailures;
                g_bakeError = error;
                return;
            }
            const std::uint32_t missing = set->missingGlyphLabels;
            const std::uint32_t fallbackLabels = set->fallbackLabels;
            MenuLabels::Publish(std::move(set));
            if ((missing > 0 || fallbackLabels > 0) && !g_summaryLogged)
                Log("[Minimap] loot menu | labels: " + std::to_string(fallbackLabels) + " label(s) use a fallback face, " +
                    std::to_string(missing) + " without full glyph coverage");
        }

        void LogSummaryOnce(std::uint32_t now)
        {
            if (g_summaryLogged)
                return;
            const bool inputKnown = GameInput::Installed() || now - g_initTick >= 30000;
            const std::shared_ptr<const MenuLabels::LabelSet> labels = MenuLabels::Current();
            const bool labelsKnown = labels != nullptr || g_bakeFailures >= 5;
            if (!inputKnown || !labelsKnown)
                return;
            g_summaryLogged = true;
            char labelPart[160];
            if (labels != nullptr)
            {
                char face[LF_FACESIZE] = {};
                for (int i = 0; i < LF_FACESIZE - 1 && labels->face[i] != 0; ++i)
                    face[i] = labels->face[i] < 128 ? static_cast<char>(labels->face[i]) : '?';
                std::snprintf(labelPart, sizeof(labelPart), "labels=%s %up %.0f ms", face, labels->bakedHeight, labels->bakeMs);
            }
            else
                std::snprintf(labelPart, sizeof(labelPart), "labels=failed (%s)", g_bakeError.c_str());
            const int renderer = g_rendererState.load();
            std::string line = "[Minimap] loot menu | input=";
            line += GameInput::Installed() ? "subclass" : (g_installResult == GameInput::InstallResult::Failed ? "fallback (subclass failed)" : "fallback (no window)");
            line += " key=" + KeyName(g_openVk.load()) + " | " + labelPart + " | renderer=";
            line += renderer == 1 ? "ok" : (renderer == 2 ? "failed" : "pending");
            line += " | shared=";
            line += g_shared.load() != nullptr ? "ok" : "failed";
            Log(line);
            if (!GameInput::Installed())
                g_fallbackLogged = true;
        }
    }

    void Initialize(LogSink log, UINT openVk)
    {
        g_log = log;
        g_openVk.store(openVk != 0 ? openVk : VK_F9);
        g_shuttingDown.store(false);
        g_core.Reset();
        g_lastOpen = false;
        g_isOpen.store(false);
        g_initTick = GetTickCount();
        g_summaryLogged = g_fallbackLogged = g_lateInstallLogged = g_sharedFailLogged = g_labelsFailedLogged = false;
        g_installTried = g_openTried = g_bakeTried = false;
        g_bakeFailures = 0;
        g_initialized.store(true);
        // First bake at the primary screen height; the present path asks for its own later.
        const int screenHeight = GetSystemMetrics(SM_CYSCREEN);
        BakeLabels(static_cast<std::uint32_t>(screenHeight > 0 ? screenHeight : 1080));
        g_bakeTried = true;
        g_lastBakeTry = g_initTick;
        g_installResult = GameInput::TryInstall(g_openVk.load());
        g_installTried = true;
        g_lastInstallTry = g_initTick;
    }

    void SetOpenKey(UINT openVk)
    {
        if (openVk == 0 || openVk == g_openVk.load())
            return;
        g_openVk.store(openVk);
        GameInput::SetOpenKey(openVk);
        Log("[Minimap] loot menu | key=" + KeyName(openVk));
    }

    void OnUpdate(std::uint32_t nowMs)
    {
        if (!g_initialized.load() || g_shuttingDown.load())
            return;

        // Input: retry the subclass at 1 Hz.
        if (!GameInput::Installed() && (!g_installTried || nowMs - g_lastInstallTry >= 1000))
        {
            g_installTried = true;
            g_lastInstallTry = nowMs;
            g_installResult = GameInput::TryInstall(g_openVk.load());
            if (GameInput::Installed() && g_fallbackLogged && !g_lateInstallLogged)
            {
                g_lateInstallLogged = true;
                Log("[Minimap] loot menu | input=subclass (window found late)");
            }
        }

        // Shared block: open at 1 Hz until it works.
        if (g_shared.load() == nullptr && (!g_openTried || nowMs - g_lastOpenTry >= 1000))
        {
            g_openTried = true;
            g_lastOpenTry = nowMs;
            LootShared* shared = OpenShared(g_mapping);
            if (shared != nullptr)
                g_shared.store(shared);
            else if (!g_sharedFailLogged && nowMs - g_initTick >= 30000)
            {
                g_sharedFailLogged = true;
                Log("[Minimap] loot menu | shared=failed (CreateFileMappingW/MapViewOfFile " + std::to_string(GetLastError()) + ")");
            }
        }

        // Labels: bake for the height the present path wants, at most once a second; give up
        // after 5 failures (the panel, pills and badges still draw).
        const std::uint32_t wanted = MenuLabels::RequestedHeight();
        if (g_bakeFailures < 5 && nowMs - g_lastBakeTry >= 1000)
        {
            const std::shared_ptr<const MenuLabels::LabelSet> current = MenuLabels::Current();
            const bool stale = current == nullptr || (wanted != 0 && current->bakedHeight != wanted) || current->openVk != g_openVk.load();
            if (stale)
            {
                g_lastBakeTry = nowMs;
                BakeLabels(wanted != 0 ? wanted : (current != nullptr ? current->bakedHeight : 1080));
            }
        }
        if (g_bakeFailures >= 5 && !g_labelsFailedLogged && g_summaryLogged)
        {
            g_labelsFailedLogged = true;
            Log("[Minimap] loot menu | labels=failed (" + g_bakeError + ")");
        }
        LogSummaryOnce(nowMs);
    }

    void Pump(std::uint32_t nowMs, bool cursorVisible, bool hasPlayer)
    {
        if (!g_initialized.load() || g_shuttingDown.load())
            return;
        std::uint64_t edges[4] = {};
        const bool subclass = GameInput::Installed();
        bool foreground = true;
        if (subclass)
            GameInput::ConsumeEdges(edges);
        else
            foreground = PollFallback(nowMs, g_core.IsOpen(), edges);
        g_core.SetInputKind(subclass ? InputKind::Subclass : InputKind::Fallback);
        const bool focusLost = GameInput::ConsumeFocusLost() || !foreground;

        const bool anyEdge = (edges[0] | edges[1] | edges[2] | edges[3]) != 0;
        if (!g_core.IsOpen() && !anyEdge && !g_lastOpen)
            return;                                      // closed and idle: nothing else to do

        SharedUse use;
        g_core.Tick(nowMs, cursorVisible, hasPlayer, focusLost);
        if (anyEdge)
        {
            if (g_core.IsOpen() && g_core.NeedsSharedRead(nowMs))
                g_core.ReadShared(use.shared, nowMs);    // toggles decide on fresh state
            g_core.HandleEdges(edges, g_openVk.load(), nowMs, !cursorVisible && hasPlayer, IsReady(use.shared) ? use.shared : nullptr);
        }
        const bool open = g_core.IsOpen();
        if (open != g_lastOpen)
        {
            g_lastOpen = open;
            GameInput::SetMenuOpen(open);
            g_isOpen.store(open);
            if (IsReady(use.shared))
                InterlockedExchange(&use.shared->menuOpen, open ? 1 : 0);
            if (open)
            {
                g_core.ReadShared(use.shared, nowMs);
                g_core.Open(nowMs);                      // re-snap knobs to the fresh state
            }
        }
        if (open && g_core.NeedsSharedRead(nowMs))
            g_core.ReadShared(use.shared, nowMs);
    }

    bool IsOpen()
    {
        return g_isOpen.load();
    }

    void PublishWorld(std::uint32_t nowMs, bool worldMapOrCursorUi, bool anyPosition, const LocalSample* sample)
    {
        if (!g_initialized.load() || g_shuttingDown.load())
            return;
        bool expected = false;
        if (!g_publishBusy.compare_exchange_strong(expected, true))
            return;                                      // the other thread is publishing
        const int ui = worldMapOrCursorUi ? 1 : 0;
        if (ui != g_lastUi || nowMs - g_lastPublish >= 100)
        {
            SharedUse use;
            if (IsReady(use.shared))
            {
                LootShared* s = use.shared;
                // Before the heartbeat: loot_mod arms only while no world was seen (9.8), so a
                // fresh heartbeat never comes without the latch of the same publish.
                if (anyPosition || sample != nullptr)
                    g_worldSeen = true;
                InterlockedExchange(&s->minimapWorldSeen, g_worldSeen ? 1 : 0);
                InterlockedExchange(&s->minimapHeartbeat, static_cast<LONG>(nowMs));
                InterlockedExchange(&s->worldMapOrCursorUi, ui);
                if (sample != nullptr && sample->playerId != 0 && sample->sampleTick != 0 &&
                    (!g_sampleWritten || static_cast<std::int32_t>(sample->sampleTick - g_lastSampleTick) > 0))
                {
                    InterlockedIncrement(&s->localPosSeq);           // odd: writing
                    for (int i = 0; i < 3; ++i)
                        InterlockedExchange64(&s->localPos[i], sample->pos[i]);
                    InterlockedExchange(&s->localPlayerId, static_cast<LONG>(sample->playerId));
                    InterlockedExchange(&s->localPosTick, static_cast<LONG>(sample->sampleTick));
                    InterlockedIncrement(&s->localPosSeq);           // even: done
                    g_sampleWritten = true;
                    g_lastSampleTick = sample->sampleTick;
                }
                g_lastPublish = nowMs;
                g_lastUi = ui;
            }
        }
        g_publishBusy.store(false);
    }

    bool BuildMenuFrame(const MenuViewport& vp, MenuFrame& out)
    {
        if (!g_initialized.load() || !g_core.IsOpen())
        {
            out.count = 0;
            return false;
        }
        if (vp.height != 0)
            MenuLabels::RequestHeight(vp.height);
        return BuildFrame(g_core, vp, out);
    }

    void NoteRenderer(bool ok)
    {
        const int state = ok ? 1 : 2;
        if (g_rendererState.exchange(state) != state && g_summaryLogged)
            Log(std::string("[Minimap] loot menu | renderer=") + (ok ? "ok" : "failed"));
    }

    void Shutdown()
    {
        if (!g_initialized.load())
            return;
        g_shuttingDown.store(true);
        g_isOpen.store(false);
        GameInput::SetMenuOpen(false);
        GameInput::Uninstall();
        // Wait (bounded) for a present or publish call that is inside a shared access.
        for (int i = 0; i < 100 && g_sharedUsers.load() != 0; ++i)
            Sleep(1);
        LootShared* shared = g_shared.exchange(nullptr);
        if (g_sharedUsers.load() == 0)
        {
            if (IsReady(shared))
                InterlockedExchange(&shared->menuOpen, 0);
            CloseShared(shared, g_mapping);
        }
        // else: leak the 4 KiB view rather than unmap it under a running reader.
        MenuLabels::ResetPublished();
        g_initialized.store(false);
    }

    const MenuCore& Core()
    {
        return g_core;
    }
}
