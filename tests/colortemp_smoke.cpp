// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Self-contained smoke test for captraw::color::ColorTemp. This is
// CaptRAW-written test code (no ART test sources). Expected multiplier
// snapshots in kSnapshots[] were derived from the fixed ART commit's formulas
// with an independent Python implementation of src/engine/colortemp.cc (same
// arrays parsed from the upstream source, Python math.exp instead of sleef
// xexp); all 23 snapshots agree with the C++ implementation to every printed
// double digit on MSVC 14.44 x64. Several further assertions are analytic
// identities of the upstream formula (g == 1, r/b scale linearly with green,
// equal dead-band, clamp equivalence), not snapshots.

#include "captraw/colortemp.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace {

using captraw::color::ColorTemp;
using captraw::color::INITIALBLACKBODY;
using captraw::color::MAXEQUAL;
using captraw::color::MAXGREEN;
using captraw::color::MAXTEMP;
using captraw::color::MAX_WB_MUL;
using captraw::color::MINEQUAL;
using captraw::color::MINGREEN;
using captraw::color::MINTEMP;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,        \
                         #condition);                                           \
        }                                                                       \
    } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                 \
    do {                                                                        \
        ++g_checks;                                                             \
        const double a_ = static_cast<double>(actual);                          \
        const double e_ = static_cast<double>(expected);                        \
        const double t_ = static_cast<double>(tolerance);                       \
        if (!(std::fabs(a_ - e_) <= t_)) {                                      \
            ++g_failures;                                                       \
            std::fprintf(stderr,                                                \
                         "FAIL %s:%d: %s = %.17g, expected %.17g (tol %.3g)\n", \
                         __FILE__, __LINE__, #actual, a_, e_, t_);              \
        }                                                                       \
    } while (false)

template <typename F>
void checkInvalid(F&& f, const char* text, int line)
{
    ++g_checks;
    bool thrown = false;
    try {
        f();
    } catch (const std::invalid_argument&) {
        thrown = true;
    } catch (...) {
    }
    if (!thrown) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: expected std::invalid_argument: %s\n",
                     __FILE__, line, text);
    }
}

#define CHECK_INVALID(...)                                                      \
    checkInvalid([&]() { __VA_ARGS__; }, #__VA_ARGS__, __LINE__)

struct Rgb {
    double r;
    double g;
    double b;
};

Rgb rgbOf(const ColorTemp& c)
{
    double r = 0.0, g = 0.0, b = 0.0;
    c.getMultipliers(r, g, b);
    return Rgb{r, g, b};
}

bool sameRgb(const Rgb& a, const Rgb& b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

bool finitePositive(const Rgb& m)
{
    return std::isfinite(m.r) && std::isfinite(m.g) && std::isfinite(m.b) &&
           m.r > 0.0 && m.g > 0.0 && m.b > 0.0;
}

struct State {
    double temp;
    double green;
    double equal;
    bool clipped;
    Rgb mul;
};

State stateOf(const ColorTemp& c)
{
    return State{c.getTemp(), c.getGreen(), c.getEqual(), c.clipped(), rgbOf(c)};
}

bool sameState(const State& a, const State& b)
{
    return a.temp == b.temp && a.green == b.green && a.equal == b.equal &&
           a.clipped == b.clipped && sameRgb(a.mul, b.mul);
}

// ---------------------------------------------------------------------------
// Approximate double snapshots of getMultipliers() for the upstream formula.
// Tolerance: 1e-9 absolute. The values were cross-checked against an
// independent Python implementation of the fixed ART formulas; differences
// between C++ libm exp and Python math.exp only affect the last bits.
// ---------------------------------------------------------------------------
struct Snapshot {
    double temp;
    double green;
    double equal;
    double r;
    double g;
    double b;
};

const Snapshot kSnapshots[] = {
    {6500.0, 1.0, 1.0, 0.99713787407592225, 1.0, 0.99959755100869474},
    {6504.0, 1.0, 1.0, 0.99676030366438029, 1.0, 1.0002016873807573},
    {6500.0, 1.0, 1.2, 0.62925977832769397, 1.0, 1.1221686719396493},
    {6500.0, 1.0, 0.8, 1.3540543951727493, 1.0, 0.90027241463578977},
    {6500.0, 1.25, 1.0, 1.2464223425949028, 1.0, 1.2494969387608683},
    {6500.0, 0.8, 1.0, 0.79771029926073789, 1.0, 0.79967804080695581},
    {3200.0, 1.0, 1.0, 1.9395076977249777, 1.0, 0.37634222768505771},
    {3200.0, 1.2, 1.0, 2.3274092372699733, 1.0, 0.45161067322206921},
    {3200.0, 0.8, 1.0, 1.5516061581799825, 1.0, 0.3010737821480462},
    {3200.0, 1.0, 0.9, 2.150267353221083, 1.0, 0.35385819286709352},
    {3200.0, 1.0, 1.1, 1.7274625300787694, 1.0, 0.40155191551361791},
    {3200.0, 0.85, 0.9, 1.82772725023792, 1.0, 0.30077946393702942},
    {1500.0, 1.0, 1.0, 7.5188121479676315, 1.0, 2.3035231343146637e-05},
    {2000.0, 1.0, 1.0, 3.8954566548285681, 1.0, 0.031577096798692465},
    {3999.5, 1.0, 1.0, 1.5301749345695084, 1.0, 0.57729026128037697},
    {4000.0, 1.0, 1.0, 1.5299920682946111, 1.0, 0.57740816074649093},
    {4001.0, 1.0, 1.0, 1.497092367334111, 1.0, 0.53058444079676359},
    {5000.0, 1.0, 1.0, 1.2073991499893941, 1.0, 0.73953272679338322},
    {7000.0, 1.0, 1.0, 0.95468043055131502, 1.0, 1.0716821883307917},
    {7001.0, 1.0, 1.0, 0.95460123512274397, 1.0, 1.0718249154515072},
    {25000.0, 1.0, 1.0, 0.67347952304662806, 1.0, 1.8961756318462748},
    {25001.0, 1.0, 1.0, 0.67347187966395017, 1.0, 1.8962110315397829},
    {60000.0, 1.0, 1.0, 0.46539461245780012, 1.0, 3.3754374263400471},
};

void testConstants()
{
    static_assert(MINTEMP == 1500.0, "MINTEMP");
    static_assert(MAXTEMP == 60000.0, "MAXTEMP");
    static_assert(MINGREEN == 0.02, "MINGREEN");
    static_assert(MAXGREEN == 10.0, "MAXGREEN");
    static_assert(MINEQUAL == 0.8, "MINEQUAL");
    static_assert(MAXEQUAL == 1.5, "MAXEQUAL");
    static_assert(INITIALBLACKBODY == 4000.0, "INITIALBLACKBODY");
    static_assert(MAX_WB_MUL == 20.0, "MAX_WB_MUL");
}

void testDefault()
{
    ColorTemp d;
    CHECK(d.getTemp() == -1.0);
    CHECK(d.getGreen() == -1.0);
    CHECK(d.getEqual() == 1.0);
    CHECK(!d.clipped());
    Rgb m = rgbOf(d);
    CHECK(m.r == 1.0);
    CHECK(m.g == 1.0);
    CHECK(m.b == 1.0);
    CHECK(sameRgb(m, rgbOf(d))); // repeated evaluation is stable
    CHECK(!d.clipped());

    ColorTemp d2;
    CHECK(d == d2);
    CHECK(!(d != d2));
    // Upstream raw-multiplier equality compares only the stored triple.
    ColorTemp rawOne(1.0, 1.0, 1.0);
    CHECK(d == rawOne);
    CHECK(rawOne.getTemp() != d.getTemp());
}

void testSnapshots()
{
    const double tol = 1e-9;
    for (std::size_t i = 0; i < sizeof(kSnapshots) / sizeof(kSnapshots[0]);
         ++i) {
        const Snapshot& s = kSnapshots[i];
        const char* model = (i % 2 == 0) ? "Custom" : "";
        ColorTemp c(s.temp, s.green, s.equal, model);
        CHECK(c.getTemp() == s.temp);
        CHECK(c.getGreen() == s.green);
        CHECK(c.getEqual() == s.equal);
        CHECK(!c.clipped());
        Rgb m = rgbOf(c);
        CHECK(m.g == 1.0);
        CHECK_NEAR(m.r, s.r, tol);
        CHECK_NEAR(m.b, s.b, tol);
        CHECK(std::max(m.r, std::max(m.g, m.b)) >= 1.0);
        CHECK(finitePositive(m));
    }
}

void testBranchThreshold()
{
    // 4000 K inclusive is Planck blackbody; just above 4000 K the daylight
    // reconstruction takes over. Upstream has a visible discontinuity there
    // (b/r about 0.3774 at 4000 K versus 0.3544 just above it).
    ColorTemp at4000(4000.0, 1.0, 1.0, "Custom");
    ColorTemp justAbove(4000.0001, 1.0, 1.0, "Custom");
    Rgb a = rgbOf(at4000);
    Rgb b = rgbOf(justAbove);
    CHECK_NEAR(a.r, 1.5299920682946111, 1e-9);
    CHECK(a.r - b.r > 0.03); // blackbody value is clearly on the other branch
    CHECK(a.b - b.b > 0.04);
    CHECK(b.r > 1.49 && b.r < 1.51);
    CHECK(at4000 == ColorTemp(4000.0, 1.0, 1.0, ""));
    CHECK(justAbove.getTemp() == 4000.0001);
}

void testGreenAndEqualDirections()
{
    const double temps[] = {3200.0, 5000.0, 6500.0};
    const double greens[] = {0.1, 0.8, 1.25, 5.0};
    for (double t : temps) {
        Rgb base = rgbOf(ColorTemp(t, 1.0, 1.0, "Custom"));
        for (double g : greens) {
            Rgb m = rgbOf(ColorTemp(t, g, 1.0, "Custom"));
            // Analytic upstream property: green divides only the G channel
            // before normalization, so r and b scale exactly by green.
            CHECK(m.g == 1.0);
            CHECK_NEAR(m.r, g * base.r, 1e-11);
            CHECK_NEAR(m.b, g * base.b, 1e-11);
            CHECK((m.r > base.r) == (g > 1.0));
            CHECK((m.b > base.b) == (g > 1.0));
        }

        Rgb e08 = rgbOf(ColorTemp(t, 1.0, 0.8, "Custom"));
        Rgb e10 = rgbOf(ColorTemp(t, 1.0, 1.0, "Custom"));
        Rgb e12 = rgbOf(ColorTemp(t, 1.0, 1.2, "Custom"));
        // equal > 1 shifts relative response away from red and toward blue.
        CHECK(e08.r > e10.r);
        CHECK(e10.r > e12.r);
        CHECK(e08.b < e10.b);
        CHECK(e10.b < e12.b);
        CHECK(e08.g == 1.0 && e10.g == 1.0 && e12.g == 1.0);

        // adj stays exactly 1.f inside the upstream dead-band 0.9999..1.0001.
        Rgb dlo = rgbOf(ColorTemp(t, 1.0, 0.99995, "Custom"));
        Rgb dhi = rgbOf(ColorTemp(t, 1.0, 1.00005, "Custom"));
        CHECK(sameRgb(dlo, e10));
        CHECK(sameRgb(dhi, e10));
    }
}

void testClamping()
{
    ColorTemp low(1000.0, 0.001, 2.0, "Custom");
    CHECK(low.getTemp() == MINTEMP);
    CHECK(low.getGreen() == MINGREEN);
    CHECK(low.getEqual() == MAXEQUAL);
    CHECK(low.clipped());
    Rgb lm = rgbOf(low);
    ColorTemp lowRef(1500.0, 0.02, 1.5, "Custom");
    CHECK(!lowRef.clipped());
    CHECK(sameRgb(lm, rgbOf(lowRef)));

    ColorTemp high(70000.0, 20.0, 0.1, "Custom");
    CHECK(high.getTemp() == MAXTEMP);
    CHECK(high.getGreen() == MAXGREEN);
    CHECK(high.getEqual() == MINEQUAL);
    CHECK(high.clipped());
    Rgb hm = rgbOf(high);
    ColorTemp highRef(60000.0, 10.0, 0.8, "Custom");
    CHECK(!highRef.clipped());
    CHECK(sameRgb(hm, rgbOf(highRef)));

    ColorTemp edgeLow(1500.0, 0.02, 0.8, "Custom");
    CHECK(!edgeLow.clipped());
    CHECK(edgeLow.getTemp() == 1500.0 && edgeLow.getGreen() == 0.02 &&
          edgeLow.getEqual() == 0.8);
    ColorTemp edgeHigh(60000.0, 10.0, 1.5, "Custom");
    CHECK(!edgeHigh.clipped());
    CHECK(edgeHigh.getTemp() == 60000.0 && edgeHigh.getGreen() == 10.0 &&
          edgeHigh.getEqual() == 1.5);

    // A single out-of-range parameter flags clipped() and clamps only itself.
    ColorTemp onlyTemp(8000.0, 1.0, 1.0, "Custom");
    CHECK(!onlyTemp.clipped());
    ColorTemp tOnly(1000.0, 1.0, 1.0, "Custom");
    CHECK(tOnly.clipped() && tOnly.getTemp() == MINTEMP && tOnly.getGreen() == 1.0 &&
          tOnly.getEqual() == 1.0);
    ColorTemp gOnly(4000.0, 0.001, 1.0, "Custom");
    CHECK(gOnly.clipped() && gOnly.getTemp() == 4000.0 && gOnly.getGreen() == MINGREEN &&
          gOnly.getEqual() == 1.0);
    ColorTemp eOnly(4000.0, 1.0, 1.5001, "Custom");
    CHECK(eOnly.clipped() && eOnly.getTemp() == 4000.0 && eOnly.getGreen() == 1.0 &&
          eOnly.getEqual() == MAXEQUAL);
    CHECK(onlyTemp.getTemp() == 8000.0);
}

void testEqualOnlyPlaceholder()
{
    // Upstream ColorTemp(equal): TEMP_TINT placeholder with temp/green = -1.
    ColorTemp p(1.25);
    CHECK(p.getTemp() == -1.0);
    CHECK(p.getGreen() == -1.0);
    CHECK(p.getEqual() == 1.25);
    CHECK(!p.clipped());
    Rgb pm = rgbOf(p);
    // getMultipliers() evaluated the model at the clamp boundaries, which sets
    // the mutable clipped_ flag (as upstream's clip() does).
    CHECK(p.clipped());
    Rgb ref = rgbOf(ColorTemp(1500.0, 0.02, 1.25, "Custom"));
    CHECK(sameRgb(pm, ref));

    // CaptRAW deviation: equal is clamped eagerly and flagged immediately.
    ColorTemp pOut(2.0);
    CHECK(pOut.getEqual() == MAXEQUAL);
    CHECK(pOut.clipped());
    CHECK(pOut.getTemp() == -1.0);
    ColorTemp pLow(0.5);
    CHECK(pLow.getEqual() == MINEQUAL);
    CHECK(pLow.clipped());
}

void testDefaults()
{
    ColorTemp u(1000.0, 0.001, 2.0, "Custom");
    CHECK(u.clipped());
    u.useDefaults(1.0);
    CHECK(u.getTemp() == 6504.0);
    CHECK(u.getGreen() == 1.0);
    CHECK(u.getEqual() == 1.0);
    CHECK(!u.clipped());
    Rgb um = rgbOf(u);
    Rgb ref = rgbOf(ColorTemp(6504.0, 1.0, 1.0, "Custom"));
    CHECK(sameRgb(um, ref));
    CHECK_NEAR(um.r, 0.99676030366438029, 1e-9);
    CHECK_NEAR(um.b, 1.0002016873807573, 1e-9);

    // CaptRAW deviation: out-of-range equal is clamped and flagged.
    u.useDefaults(2.0);
    CHECK(u.getEqual() == MAXEQUAL);
    CHECK(u.clipped());
    CHECK(u.getTemp() == 6504.0);
    Rgb u2m = rgbOf(u);
    Rgb ref2 = rgbOf(ColorTemp(6504.0, 1.0, 1.5, "Custom"));
    CHECK(sameRgb(u2m, ref2));

    ColorTemp u3(5000.0, 1.0, 1.0, "Custom");
    u3.useDefaults(0.5);
    CHECK(u3.getEqual() == MINEQUAL);
    CHECK(u3.clipped());
    CHECK(sameRgb(rgbOf(u3), rgbOf(ColorTemp(6504.0, 1.0, 0.8, "Custom"))));
}

void testRawMultiplierMode()
{
    // Three-double constructor is the upstream raw-multiplier constructor: the
    // triple is kept verbatim, not normalized.
    ColorTemp raw(2.0, 1.0, 0.5);
    CHECK(raw.getEqual() == 1.0);
    CHECK(raw.getTemp() >= MINTEMP && raw.getTemp() <= MAXTEMP);
    CHECK(raw.getGreen() >= MINGREEN && raw.getGreen() <= MAXGREEN);
    CHECK(!raw.clipped());
    Rgb rm = rgbOf(raw);
    CHECK(rm.r == 2.0);
    CHECK(rm.g == 1.0);
    CHECK(rm.b == 0.5);
    CHECK_NEAR(raw.getTemp(), 3458.003998, 0.51);
    CHECK_NEAR(raw.getGreen(), 1.12590648734, 2.5e-3);

    // Temp/green estimated by mul2temp reproduce the same r:g:b ratios.
    ColorTemp fromTg(raw.getTemp(), raw.getGreen(), 1.0, "Custom");
    Rgb tg = rgbOf(fromTg);
    CHECK(tg.g == 1.0);
    CHECK_NEAR(tg.r / tg.g, 2.0, 2.0e-2 * 2.0);
    CHECK_NEAR(tg.b / tg.g, 0.5, 2.0e-2 * 0.5);

    // Four-double constructor converts to temperature mode.
    ColorTemp conv(2.0, 1.0, 0.5, 1.0);
    CHECK(conv.getTemp() >= MINTEMP && conv.getTemp() <= MAXTEMP);
    CHECK(conv.getGreen() >= MINGREEN && conv.getGreen() <= MAXGREEN);
    CHECK(conv.getEqual() == 1.0);
    Rgb cm = rgbOf(conv);
    CHECK(cm.g == 1.0);
    CHECK(finitePositive(cm));
    CHECK_NEAR(cm.r, 2.0, 2.0e-2 * 2.0);
    CHECK_NEAR(cm.b, 0.5, 2.0e-2 * 0.5);
}

void testUpdate()
{
    // update() matches the multiplier constructor in temperature mode.
    ColorTemp u;
    u.update(1.9395076977249777, 1.0, 0.37634222768505771, 1.0);
    CHECK(u.getEqual() == 1.0);
    CHECK_NEAR(u.getTemp(), 3200.0, 0.51);
    CHECK_NEAR(u.getGreen(), 1.0001755, 2.5e-3);
    CHECK(!u.clipped());
    Rgb um = rgbOf(u);
    CHECK(um.g == 1.0);
    CHECK_NEAR(um.r, 1.9395076977249777, 2.0e-3);
    CHECK_NEAR(um.b, 0.37634222768505771, 2.0e-3);

    // update() switches a raw-multiplier object to temperature mode.
    ColorTemp raw(2.0, 1.0, 0.5);
    raw.update(2.0, 1.0, 0.5, 1.0);
    Rgb sw = rgbOf(raw);
    CHECK(sw.g == 1.0); // no longer the verbatim (2, 1, 0.5)
    CHECK(raw == ColorTemp(raw.getTemp(), raw.getGreen(), 1.0, "Custom"));

    // equal is clamped and flagged in update() (CaptRAW consistency).
    ColorTemp eq(6500.0, 1.0, 1.0, "Custom");
    Rgb snap = rgbOf(eq);
    eq.update(snap.r, snap.g, snap.b, 2.0);
    CHECK(eq.getEqual() == MAXEQUAL);
    CHECK(eq.clipped());
    Rgb em = rgbOf(eq);
    CHECK(sameRgb(em, rgbOf(ColorTemp(eq.getTemp(), eq.getGreen(), MAXEQUAL, "Custom"))));
    ColorTemp eq2(6500.0, 1.0, 1.0, "Custom");
    eq2.update(snap.r, snap.g, snap.b, 0.5);
    CHECK(eq2.getEqual() == MINEQUAL);
    CHECK(eq2.clipped());

    // Extreme ratio: temperature pins to a boundary and/or green clamps.
    ColorTemp red(1e6, 1.0, 1.0, 1.0); // four doubles: multipliers + equal
    CHECK(red.clipped());
    CHECK(red.getTemp() <= 1501.0);
    CHECK(red.getGreen() == MAXGREEN);
    Rgb redm = rgbOf(red);
    CHECK(finitePositive(redm) && redm.g == 1.0);

    ColorTemp blue(1.0, 1.0, 1e6, 1.0);
    CHECK(blue.getTemp() >= 59999.0);
    CHECK(blue.getGreen() >= MINGREEN && blue.getGreen() <= MAXGREEN);
    Rgb bluem = rgbOf(blue);
    CHECK(finitePositive(bluem) && bluem.g == 1.0);
}

void testEquality()
{
    ColorTemp a(6500.0, 1.0, 1.0, "Custom");
    ColorTemp b(6500.0, 1.0, 1.0, "");
    ColorTemp c(6501.0, 1.0, 1.0, "Custom");
    ColorTemp d(6500.0, 1.01, 1.0, "Custom");
    ColorTemp e(6500.0, 1.0, 1.2, "Custom");
    ColorTemp f(6500.0, 1.0, 0.8, "Custom");
    CHECK(a == b);
    CHECK(!(a != b));
    CHECK(a != c);
    CHECK(a != d);
    // Upstream TEMP_TINT equality compares only temp and green: equal is
    // ignored, and the 1e-10 tolerance is strict '<'.
    CHECK(a == e);
    CHECK(a == f);
    CHECK(a == ColorTemp(6500.0 + 5e-11, 1.0, 1.0, "Custom"));
    CHECK(a != ColorTemp(6500.0 + 2e-10, 1.0, 1.0, "Custom"));
    CHECK(a == ColorTemp(6500.0, 1.0 + 5e-11, 1.0, "Custom"));
    CHECK(a != ColorTemp(6500.0, 1.0 + 2e-10, 1.0, "Custom"));

    // clipped() is not part of equality either.
    ColorTemp clampedLow(1000.0, 0.001, 1.4, "Custom");
    ColorTemp plain(1500.0, 0.02, 0.8, "Custom");
    CHECK(clampedLow.clipped());
    CHECK(!plain.clipped());
    CHECK(clampedLow == plain);

    // Placeholder objects compare equal (temp = green = -1) regardless of equal.
    CHECK(ColorTemp(1.25) == ColorTemp(1.4));
    // ... but temp/green are still compared, so a real temperature differs.
    CHECK(ColorTemp(1.25) != ColorTemp(1500.0, 0.02, 0.8, "Custom"));

    // Raw-multiplier mode compares the stored triple exactly and ignores
    // equal/temp/green estimates.
    ColorTemp r1(2.0, 1.0, 0.5);
    ColorTemp r2(2.0, 1.0, 0.5);
    ColorTemp r3(2.0, 1.0, 0.5000000000000001);
    CHECK(r1 == r2);
    CHECK(r1 != r3);
    // Different modes are never equal.
    CHECK(r1 != ColorTemp(r1.getTemp(), r1.getGreen(), 1.0, "Custom"));
    CHECK(ColorTemp() != ColorTemp(6504.0, 1.0, 1.0, "Custom"));
}

void testInvalidInputs()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // Temperature constructor: non-finite values throw.
    CHECK_INVALID(ColorTemp c(nan, 1.0, 1.0, "Custom"));
    CHECK_INVALID(ColorTemp c(inf, 1.0, 1.0, "Custom"));
    CHECK_INVALID(ColorTemp c(-inf, 1.0, 1.0, "Custom"));
    CHECK_INVALID(ColorTemp c(6500.0, nan, 1.0, "Custom"));
    CHECK_INVALID(ColorTemp c(6500.0, inf, 1.0, "Custom"));
    CHECK_INVALID(ColorTemp c(6500.0, -inf, 1.0, "Custom"));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, nan, "Custom"));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, inf, ""));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, -inf, ""));
    CHECK_INVALID(ColorTemp c(nan, nan, nan, "Custom"));

    // Only the two upstream model spellings are accepted.
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, 1.0, "Camera"));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, 1.0, "Auto"));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, 1.0, "Daylight"));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, 1.0, "custom"));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, 1.0, "Custom "));
    CHECK_INVALID(ColorTemp c(6500.0, 1.0, 1.0, "imagen"));

    // Equal-only constructor.
    CHECK_INVALID(ColorTemp c(nan));
    CHECK_INVALID(ColorTemp c(inf));
    CHECK_INVALID(ColorTemp c(-inf));

    // Multiplier constructors reject non-finite and non-positive multipliers.
    const double badMuls[] = {nan, inf, -inf, 0.0, -0.0, -1.0, -1e-300};
    for (double bad : badMuls) {
        CHECK_INVALID(ColorTemp c(bad, 1.0, 1.0));
        CHECK_INVALID(ColorTemp c(1.0, bad, 1.0));
        CHECK_INVALID(ColorTemp c(1.0, 1.0, bad));
        CHECK_INVALID(ColorTemp c(bad, 1.0, 1.0, 1.0));
        CHECK_INVALID(ColorTemp c(1.0, bad, 1.0, 1.0));
        CHECK_INVALID(ColorTemp c(1.0, 1.0, bad, 1.0));
    }
    CHECK_INVALID(ColorTemp c(1.0, 1.0, 1.0, nan));
    CHECK_INVALID(ColorTemp c(1.0, 1.0, 1.0, inf));
    CHECK_INVALID(ColorTemp c(1.0, 1.0, 1.0, -inf));

    // update(): throws and leaves the object unchanged (strong guarantee).
    ColorTemp keep(6000.0, 1.2, 1.1, "Custom");
    const State before = stateOf(keep);
    CHECK_INVALID(keep.update(nan, 1.0, 1.0, 1.0));
    CHECK_INVALID(keep.update(1.0, inf, 1.0, 1.0));
    CHECK_INVALID(keep.update(1.0, 1.0, -inf, 1.0));
    CHECK_INVALID(keep.update(1.0, 1.0, 1.0, nan));
    CHECK_INVALID(keep.update(1.0, 1.0, 1.0, inf));
    CHECK_INVALID(keep.update(0.0, 1.0, 1.0, 1.0));
    CHECK_INVALID(keep.update(1.0, -0.0, 1.0, 1.0));
    CHECK_INVALID(keep.update(1.0, 1.0, -2.0, 1.0));
    CHECK_INVALID(keep.update(-1e-300, 1.0, 1.0, 1.0));
    CHECK(sameState(before, stateOf(keep)));

    // useDefaults(): throws on non-finite equal and leaves the object unchanged.
    CHECK_INVALID(keep.useDefaults(nan));
    CHECK_INVALID(keep.useDefaults(inf));
    CHECK(sameState(before, stateOf(keep)));

    // mul2temp(): throws on bad inputs and leaves outputs untouched.
    ColorTemp caller;
    for (double bad : badMuls) {
        double ot = 123.456, og = 7.89;
        CHECK_INVALID(caller.mul2temp(bad, 1.0, 1.0, 1.0, ot, og));
        CHECK(ot == 123.456 && og == 7.89);
        CHECK_INVALID(caller.mul2temp(1.0, bad, 1.0, 1.0, ot, og));
        CHECK(ot == 123.456 && og == 7.89);
        CHECK_INVALID(caller.mul2temp(1.0, 1.0, bad, 1.0, ot, og));
        CHECK(ot == 123.456 && og == 7.89);
    }
    for (double badEqual : {nan, inf, -inf}) {
        double ot = 123.456, og = 7.89;
        CHECK_INVALID(caller.mul2temp(1.0, 1.0, 1.0, badEqual, ot, og));
        CHECK(ot == 123.456 && og == 7.89);
    }
    CHECK(caller.getTemp() == -1.0 && caller.getGreen() == -1.0 &&
          caller.getEqual() == 1.0 && !caller.clipped());
}

void testExtremeFiniteValues()
{
    const double dmax = std::numeric_limits<double>::max();
    const double dlow = -dmax;
    const double denorm = std::numeric_limits<double>::denorm_min();

    ColorTemp hi(dmax, dmax, dmax, "Custom");
    CHECK(hi.getTemp() == MAXTEMP && hi.getGreen() == MAXGREEN &&
          hi.getEqual() == MAXEQUAL && hi.clipped());
    CHECK(finitePositive(rgbOf(hi)));

    ColorTemp lo(dlow, dlow, dlow, "Custom");
    CHECK(lo.getTemp() == MINTEMP && lo.getGreen() == MINGREEN &&
          lo.getEqual() == MINEQUAL && lo.clipped());
    CHECK(finitePositive(rgbOf(lo)));

    ColorTemp negZero(-0.0, -0.0, -0.0, "Custom");
    CHECK(negZero.getTemp() == MINTEMP && negZero.getGreen() == MINGREEN &&
          negZero.getEqual() == MINEQUAL && negZero.clipped());
    CHECK(finitePositive(rgbOf(negZero)));

    ColorTemp tiny(denorm, denorm, denorm, "Custom");
    CHECK(tiny.getTemp() == MINTEMP && tiny.getGreen() == MINGREEN &&
          tiny.getEqual() == MINEQUAL && tiny.clipped());
    CHECK(finitePositive(rgbOf(tiny)));

    ColorTemp mixed(1e300, 1e-300, 1.0001, "Custom");
    CHECK(mixed.getTemp() == MAXTEMP && mixed.getGreen() == MINGREEN &&
          mixed.clipped());
    CHECK(finitePositive(rgbOf(mixed)));

    ColorTemp mixed2(-1e300, 1e300, -1e-300, "Custom");
    CHECK(mixed2.getTemp() == MINTEMP && mixed2.getGreen() == MAXGREEN &&
          mixed2.getEqual() == MINEQUAL && mixed2.clipped());
    CHECK(finitePositive(rgbOf(mixed2)));

    // Raw-multiplier mode keeps extreme finite triples verbatim.
    ColorTemp raw(dmax, denorm, 1e300);
    CHECK(raw.clipped()); // denorm/dmax underflows to 0, so green clamps to 10
    CHECK(raw.getGreen() == MAXGREEN);
    Rgb rm = rgbOf(raw);
    CHECK(rm.r == dmax && rm.g == denorm && rm.b == 1e300);
    CHECK(raw.getTemp() >= MINTEMP && raw.getTemp() <= MAXTEMP);
    CHECK(raw.getGreen() >= MINGREEN && raw.getGreen() <= MAXGREEN);

    // A zero/underflowed ratio may overflow green or b/r internally, but only
    // through IEEE infinity that the upstream clamp turns into a boundary; the
    // stored multipliers returned in raw mode stay the validated finite input.
    ColorTemp rawWild(1e-300, 1e300, 1.0);
    CHECK(rawWild.clipped());
    Rgb wm = rgbOf(rawWild);
    CHECK(wm.r == 1e-300 && wm.g == 1e300 && wm.b == 1.0);
    CHECK(rawWild.getTemp() >= MINTEMP && rawWild.getTemp() <= MAXTEMP);
    CHECK(rawWild.getGreen() >= MINGREEN && rawWild.getGreen() <= MAXGREEN);
}

void testFiniteGrid()
{
    const double dmax = std::numeric_limits<double>::max();
    const double denorm = std::numeric_limits<double>::denorm_min();
    const double temps[] = {dmax, 1e300, 65000.0, -1500.0, -1000.0, -1.0,
                            -0.0, 0.0, denorm, 1000.0, 1499.999, 1500.0,
                            3200.0, 3999.999, 4000.0, 4000.001, 6504.0,
                            60000.0, 60000.001, 1e6, -1e300, -dmax};
    const double greens[] = {-dmax, -10.0, -0.0, denorm, 0.019, 0.02,
                             0.5, 1.0, 2.0, 10.0, 10.001, 1e300, dmax};
    const double equals[] = {-dmax, -1.0, 0.0, 0.7999, 0.8, 0.99995, 1.0,
                             1.00005, 1.5, 1.5001, 1e300, dmax};
    long cases = 0;
    for (double t : temps) {
        for (double g : greens) {
            for (double e : equals) {
                ColorTemp c(t, g, e, "Custom");
                const bool expectClip = t < MINTEMP || t > MAXTEMP ||
                                        g < MINGREEN || g > MAXGREEN ||
                                        e < MINEQUAL || e > MAXEQUAL;
                CHECK(std::isfinite(c.getTemp()) && c.getTemp() >= MINTEMP &&
                      c.getTemp() <= MAXTEMP);
                CHECK(std::isfinite(c.getGreen()) && c.getGreen() >= MINGREEN &&
                      c.getGreen() <= MAXGREEN);
                CHECK(std::isfinite(c.getEqual()) && c.getEqual() >= MINEQUAL &&
                      c.getEqual() <= MAXEQUAL);
                CHECK(c.clipped() == expectClip);
                Rgb m = rgbOf(c);
                CHECK(finitePositive(m));
                CHECK(m.g == 1.0);
                CHECK(std::max(m.r, std::max(m.g, m.b)) >= 1.0);
                CHECK(sameRgb(m, rgbOf(c)));
                ++cases;
            }
        }
    }
    CHECK(cases == 22 * 13 * 12);

    // Multiplier constructors over extreme finite positive triples.
    const double muls[] = {denorm, 1e-300, 1e-100, 0.02, 1.0, 50.0, 1e100,
                           1e300, dmax};
    const double eqs[] = {0.8, 1.0, 1.5};
    long rawCases = 0;
    for (double r : muls) {
        for (double g : muls) {
            for (double b : muls) {
                ColorTemp raw(r, g, b);
                Rgb rm = rgbOf(raw);
                CHECK(rm.r == r && rm.g == g && rm.b == b);
                CHECK(finitePositive(rm));
                CHECK(std::isfinite(raw.getTemp()) && raw.getTemp() >= MINTEMP &&
                      raw.getTemp() <= MAXTEMP);
                CHECK(std::isfinite(raw.getGreen()) &&
                      raw.getGreen() >= MINGREEN && raw.getGreen() <= MAXGREEN);
                CHECK(raw.getEqual() == 1.0);
                for (double e : eqs) {
                    ColorTemp conv(r, g, b, e);
                    CHECK(conv.getEqual() == e);
                    CHECK(std::isfinite(conv.getTemp()) &&
                          conv.getTemp() >= MINTEMP && conv.getTemp() <= MAXTEMP);
                    CHECK(std::isfinite(conv.getGreen()) &&
                          conv.getGreen() >= MINGREEN &&
                          conv.getGreen() <= MAXGREEN);
                    Rgb cm = rgbOf(conv);
                    CHECK(finitePositive(cm));
                    CHECK(cm.g == 1.0);
                    CHECK(std::max(cm.r, std::max(cm.g, cm.b)) >= 1.0);
                }
                ++rawCases;
            }
        }
    }
    CHECK(rawCases == 9 * 9 * 9);
}

void testRoundTrip()
{
    // "Reasonable invertible range": temperatures away from the upstream
    // 4000 K blackbody/daylight jump (the inverse is non-unique for ratios in
    // the jump; see colortemp.hpp), greens across [MINGREEN, MAXGREEN] and
    // equals across [MINEQUAL, MAXEQUAL]. Tolerances are justified by the
    // upstream 1 K bisection bracket (<= 0.51 K temperature error; the observed
    // worst cases on this MSVC x64 build are printed below and are inside
    // 0.45 K / 0.181 % green / 0.507 % multipliers). Round-trip through a
    // clamped green at the 0.02/10 edges may set clipped() on the copy; only
    // the numeric tolerances are asserted.
    const double temps[] = {1500.0, 1600.0, 2000.0, 2500.0, 3000.0, 3200.0,
                            3500.0, 3800.0, 3900.0, 4200.0, 4500.0, 5000.0,
                            5500.0, 6000.0, 6504.0, 7000.0, 7500.0, 9000.0,
                            12000.0, 20000.0, 25000.0, 30000.0, 45000.0,
                            60000.0};
    const double greens[] = {0.02, 0.1, 0.5, 0.8, 1.0, 1.25, 2.0, 5.0, 10.0};
    const double equals[] = {0.8, 1.0, 1.2, 1.5};
    const double kMaxTempErr = 0.51;      // K
    const double kMaxGreenRel = 2.5e-3;
    const double kMaxMulRel = 8e-3;
    double worstTemp = 0.0, worstGreen = 0.0, worstMul = 0.0;
    long cases = 0;
    for (double t : temps) {
        for (double g : greens) {
            for (double e : equals) {
                ColorTemp orig(t, g, e, "Custom");
                CHECK(!orig.clipped());
                Rgb om = rgbOf(orig);

                ColorTemp back(om.r, om.g, om.b, e);
                const double dt = std::fabs(back.getTemp() - t);
                const double dg = std::fabs(back.getGreen() - g) / g;
                Rgb bm = rgbOf(back);
                const double dm = std::max({std::fabs(bm.r - om.r) / om.r,
                                            std::fabs(bm.g - om.g) / om.g,
                                            std::fabs(bm.b - om.b) / om.b});
                CHECK(dt <= kMaxTempErr);
                CHECK(dg <= kMaxGreenRel);
                CHECK(dm <= kMaxMulRel);
                CHECK(back.getEqual() == e);
                worstTemp = std::max(worstTemp, dt);
                worstGreen = std::max(worstGreen, dg);
                worstMul = std::max(worstMul, dm);

                // Direct mul2temp() on an idle default object gives the same
                // estimate and leaves temp/green/equal/raw multipliers alone.
                ColorTemp idle;
                double mt = -7.0, mg = -7.0;
                idle.mul2temp(om.r, om.g, om.b, e, mt, mg);
                CHECK_NEAR(mt, back.getTemp(), 1e-9);
                CHECK_NEAR(mg, back.getGreen(), 1e-12);
                CHECK(idle.getTemp() == -1.0 && idle.getGreen() == -1.0 &&
                      idle.getEqual() == 1.0);
                // mul2temp() may clamp the computed green and flag clipped_
                // (upstream clip() has the same mutable side effect); the
                // flag must agree with the copy built from the multipliers.
                CHECK(idle.clipped() == back.clipped());
                Rgb im = rgbOf(idle);
                CHECK(im.r == 1.0 && im.g == 1.0 && im.b == 1.0);
                ++cases;
            }
        }
    }
    CHECK(cases == 24 * 9 * 4);
    CHECK(worstTemp <= kMaxTempErr);
    CHECK(worstGreen <= kMaxGreenRel);
    CHECK(worstMul <= kMaxMulRel);
    std::printf("roundtrip grid: %ld cases, worst |dT|=%.4f K, worst green rel=%.3g, "
                "worst multiplier rel=%.3g\n",
                cases, worstTemp, worstGreen, worstMul);

    // Concrete direct mul2temp() example from the 6500 K snapshot.
    ColorTemp idle;
    double t6500 = 0.0, g6500 = 0.0;
    idle.mul2temp(0.99713787407592225, 1.0, 0.99959755100869474, 1.0, t6500,
                  g6500);
    CHECK_NEAR(t6500, 6500.0, 0.51);
    CHECK_NEAR(g6500, 1.0, kMaxGreenRel);

    // Raw-multiplier mode: the estimated temp/green reproduce the stored
    // ratios to within the same bisection resolution + 1 K green/ratio error.
    const double kRawRel = 1e-2;
    long rawCases = 0;
    double worstRaw = 0.0;
    for (double t : temps) {
        for (double g : greens) {
            ColorTemp orig(t, g, 1.0, "Custom");
            Rgb om = rgbOf(orig);
            ColorTemp raw(om.r, om.g, om.b);
            Rgb stored = rgbOf(raw);
            CHECK(stored.r == om.r && stored.g == om.g && stored.b == om.b);
            ColorTemp fromTg(raw.getTemp(), raw.getGreen(), 1.0, "Custom");
            Rgb tm = rgbOf(fromTg);
            const double er = std::fabs(tm.r / tm.g - om.r / om.g) / (om.r / om.g);
            const double eb = std::fabs(tm.b / tm.g - om.b / om.g) / (om.b / om.g);
            CHECK(er <= kRawRel);
            CHECK(eb <= kRawRel);
            worstRaw = std::max(worstRaw, std::max(er, eb));
            ++rawCases;
        }
    }
    CHECK(rawCases == 24 * 9);
    std::printf("raw-multiplier temp/green reproduction: %ld cases, worst rel=%.3g\n",
                rawCases, worstRaw);
}

} // namespace

int main()
{
    testConstants();
    testDefault();
    testSnapshots();
    testBranchThreshold();
    testGreenAndEqualDirections();
    testClamping();
    testEqualOnlyPlaceholder();
    testDefaults();
    testRawMultiplierMode();
    testUpdate();
    testEquality();
    testInvalidInputs();
    testExtremeFiniteValues();
    testFiniteGrid();
    testRoundTrip();

    std::printf("colortemp_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
