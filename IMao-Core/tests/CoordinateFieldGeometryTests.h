#pragma once
// Shared decoder properties. The real ONNX tests use a separate rasterizer.
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace FieldSamples {
inline std::vector<CoordinateFields::Glyph> Locations(const std::string& text, double origin, double pitch,
                                                      double dateDistance = 2.2,
                                                      const std::string& suffix = "2088-07-16") {
    std::vector<CoordinateFields::Glyph> result;
    double x = origin;
    for (const char c : text + " " + suffix) {
        if (c == ' ') {
            x += (dateDistance - 1.) * pitch;
            continue;
        }
        const double offset = c == '-' ? -3.0 : c == ',' ? -4.1 : 0.;
        result.push_back({c, x + pitch * offset / 16.870, pitch, .999, 3});
        x += pitch * (c == '-' ? 11.791 : c == ',' ? 8.714 : 16.870) / 16.870;
    }
    return result;
}

inline void CheckGeometry() {
    using namespace CoordinateFields;
    const auto demand = [](bool ok, const std::string& what) {
        if (!ok) throw std::runtime_error(what);
    };
    for (const double pitch : {14.55, 16.45, 18.1}) {
        for (int nx = 1; nx <= 5; ++nx) for (int ny = 1; ny <= 5; ++ny)
        for (int nz = 1; nz <= 4; ++nz) for (int signs = 0; signs < 8; ++signs) {
            const auto axis = [&](int n, int bit) {
                return (signs & bit ? "-" : "") + std::string(n, '1');
            };
            const auto xy = axis(nx, 1) + "," + axis(ny, 2);
            const auto text = xy + "," + axis(nz, 4);
            auto all = Locations(text, 1.81 * pitch, pitch);
            const auto decoded = Decode(all);
            demand(decoded.Text() == text && decoded.hasHeight, "lost full reading " + text);
            for (size_t i = 0; i < text.size(); ++i) {
                auto cut = all;
                cut.erase(cut.begin() + i);
                const auto r = Decode(cut);
                demand(!r.valid || (i > xy.size() && r.XY() == xy && !r.hasHeight),
                       "hole at " + std::to_string(i) + " in " + text + " yielded " + r.Text());
            }
            auto narrow = Decode(Locations(text, 1.81 * pitch, pitch, 1.72));
            demand(narrow.valid && narrow.Text() == xy && !narrow.hasHeight, "ambiguous suffix " + text);
            all.resize(text.size());
            demand(Decode(all).Text() == text, "date required for " + text);
        }
    }
    for (const auto text : {"-0,42,8", "20001,1,0", "1,-20001,0", "210000,1,0",
                             "00,2,3", "-,1,2", "1,2,", "1,2,-", "1,2", "1,2,  2027-01-01"}) {
        demand(!Decode(Locations(text, 30., 16.4)).valid, std::string("invalid XY accepted ") + text);
    }
    for (const auto text : {"1,2,-0", "1,2,00", "1,2,-5001", "1,2,10000"})
        demand(!Decode(Locations(text, 30., 16.4)).hasHeight, std::string("invalid Z accepted ") + text);
    // An explicit sign can move with the whole readout. At the same origin
    // an unsigned number must still pass the missing-sign check.
    // A cropped first digit may leave a short bar in the next slot.
    // Do not accept it as a displaced negative sign without a solid anchor.
    auto remnant = Locations("-807,2878,788", 34.3, 15.9);
    remnant.front().score = .972;
    demand(!Decode(remnant).valid, "lost first digit interpreted as a minus");
    remnant.front().score = .999;
    demand(Decode(remnant).valid, "strong, shifted minus rejected");
    auto shifted = Decode(Locations("-751,1326,40", 38.6, 18.1));
    demand(shifted.Text() == "-751,1326,40", "lost signed readout after horizontal shift");
    demand(!Decode(Locations("751,1326,40", 42., 16.4)).valid, "missing minus accepted");
    auto wide = Locations("-750,1310,44", 53., 14.55);
    demand(Decode(wide).Text() == "-750,1310,44", "extra padding hid a fully visible signed X");
    wide.front().score = .98;
    demand(!Decode(wide).valid, "weak evidence outside normal origin window");
    wide.erase(wide.begin());
    demand(!Decode(wide).valid, "left padding supplied a sign");
    auto example = Decode(Locations("333,111,0", 30., 16.4));
    example.needsCheck = true;
    example.Check(true, 333, 111, false, 0, .98);
    demand(example.valid && !example.hasHeight, "unconfirmed Z reintroduced");
    example.Check(true, -333, 111, true, 0, .98);
    demand(!example.valid, "disagreement accepted");
    // A centered 90% crop cuts off the sign and leaves the leading digit
    // close to the edge. Its presence rules out the plausible shorter X.
    for (const auto text : {"750,1310,44", "1218,-6725,714"}) {
        auto clipped = Locations(text, 12.7, 18.53);
        clipped.front().score = .998;
        Line left;
        for (const auto& g : clipped) left.Add(g);
        demand(!Decode(left.Glyphs()).valid, std::string("discarded a clipped leading digit in ") + text);
    }
    // A one-column activation in the separator can be neither published
    // as an extra digit nor silently deleted to complete a height.
    const std::string compact = "-751,1326,40";
    auto noisy = Locations(compact, 31., 18.);
    const auto split = compact.size();
    noisy.insert(noisy.begin() + split, Glyph{'1', noisy[split - 1].x + 18., 18., .96, 1});
    auto waiting = Decode(noisy);
    demand(waiting.Text() == "-751,1326" && !waiting.hasHeight, "spurious date digit entered height");
    auto refused = waiting;
    refused.Check(false, 0, 0, false, 0, 0);
    demand(refused.valid && !refused.hasHeight, "unverified height after a failed check");
    auto disagreed = waiting;
    disagreed.Check(true, -751, 1326, true, 401, .98);
    demand(disagreed.valid && !disagreed.hasHeight, "verifier supplied an extra digit");
    waiting.Check(true, -751, 1326, true, 40, .98);
    demand(waiting.Text() == compact && waiting.hasHeight, "lost independent boundary confirmation");
    noisy[split].support = 3;
    auto realDigit = Decode(noisy);
    realDigit.Check(true, -751, 1326, true, 40, .98);
    demand(!realDigit.hasHeight, "strong extra digit discarded to match verifier");
    // A verifier that reads beyond the observed coordinate could
    // collapse different years into different answers for the same XY.
    // The crop calculation uses the original line, before the phone inset.
    for (const auto* suffix : {"1969", "2040-1", "3012-12-12", ""}) {
        const auto line = Locations(compact, 31., 18., 2.2, suffix);
        const auto observed = Decode(line);
        const auto expected = static_cast<int>(std::lround((line[split - 1].x + 9.54) * 28. / 32));
        demand(observed.VerificationWidth(28, 2, 250) == expected - 2, "wrong phone cut");
        demand(observed.VerificationWidth(28, 0, 280) == expected, "calendar changed verification");
        demand(observed.VerificationWidth(28, 0, 120) == 120, "verifier stretched short strip");
    }
    auto partial = Locations(compact, 31., 18., 1.72);
    const auto xyOnly = Decode(partial);
    demand(!xyOnly.hasHeight && xyOnly.VerificationWidth(32, 0, 320) < partial[split - 1].x,
           "ambiguous suffix reached XY verification");
    auto unclear = Locations(compact, 31., 18.);
    unclear[split - 1].conflict = .92;
    demand(Decode(unclear).VerificationWidth(28, 2, 250) == 250, "uncertain height self-confirmed");
    auto changing = Locations("123,-42,72", 30., 16.4);
    changing[1].conflict = .999;
    auto xyOverlap = Decode(changing);
    demand(xyOverlap.NeedsCheck(), "overlapping XY ignored");
    xyOverlap.Check(true, 133, -42, true, 72, .99);
    demand(!xyOverlap.valid, "alternative XY accepted during overlay");
    changing[1].score = .79;
    demand(!Decode(changing).valid, "ambiguous overlapping digit was trusted");
    changing[1].score = .88;
    changing[1].local = .99;
    auto firm = Decode(changing);
    demand(firm.valid && firm.NeedsCheck(), "lost locally clear digit awaiting confirmation");
    firm.Check(true, 123, -42, true, 72, .97);
    demand(firm.Text() == "123,-42,72" && firm.xyScore <= .88, "verification upgraded confidence");
    changing[1].local = .82;
    demand(!Decode(changing).valid, "weak double exposure bypassed direct evidence");
    changing[1].score = .965;
    changing[1].local = .15;
    auto disagreedLocally = Decode(changing);
    disagreedLocally.Check(true, 123, -42, true, 72, .98);
    demand(!disagreedLocally.valid, "two correlated full-line reads overrode a local conflict");
    changing[1].local = 1.;
    changing[1].score = .99;
    changing[1].conflict = 0.;
    changing[9].conflict = .999;
    auto heightOverlap = Decode(changing);
    demand(heightOverlap.Text() == "123,-42" && !heightOverlap.hasHeight, "overlapping height trusted");
    heightOverlap.Check(true, 123, -42, true, 72, .98);
    demand(!heightOverlap.hasHeight, "correlated error overrode a clear double exposure");
    changing[9].conflict = .95;
    auto maybeHeight = Decode(changing);
    demand(maybeHeight.NeedsCheck() && !maybeHeight.hasHeight, "uncertain height bypassed verification");
    maybeHeight.Check(true, 123, -42, true, 72, .98);
    demand(maybeHeight.hasHeight && maybeHeight.Text() == "123,-42,72", "height confirmation ignored");
    changing[9].conflict = 0.;
    changing[10].conflict = .999;
    demand(Decode(changing).Text() == "123,-42,72", "conflict on date changed the coordinate");
    // A short numeric first field followed without a gap by an infix
    // separator is also a suffix. An isolated dash cannot prove this.
    for (const auto* text : {"12,-7,0", "-741,4,2", "6,10,-75"}) {
        for (const auto* date : {"1-2-2077", "07-11-33", "31-12-77", "2100-12-31"}) {
            const auto line = Locations(text, 30., 16., 2.2, date);
            demand(Decode(line).Text() == text, "short calendar field changed height");
        }
        for (const auto* date : {"9", "9-", "-7", "9- "}) {
            const auto line = Locations(text, 30., 16., 2.2, date);
            demand(!Decode(line).hasHeight, "short, incomplete suffix proved height");
        }
    }
    // A false peak in the separator can make a cut-off last digit
    // look like a shorter, complete height followed by another year.
    for (const auto c : {"123,42,1", "-780,-65,-181"}) {
        auto ghost = Locations(c, 30., 16.);
        auto& firstSuffix = ghost[std::string_view(c).size()];
        firstSuffix.score = .88;
        firstSuffix.local = .2;
        firstSuffix.blank = .32;
        const auto observed = Decode(ghost);
        demand(observed.valid && !observed.hasHeight, "background proved the end of a truncated height");
    }
    // The central classifier can see punctuation implied by adjacent
    // characters. The short-window classifier sees only local strokes.
    // Disagreeing evidence must affect a result even when its primary
    // class logit is very large.
    demand(kChannels == 2 * kClasses + 3, "missing local character evidence");
    const std::string visible = "-32,-7,-12";
    const auto simulate = [&](size_t suspect, char alternative, float boost) {
        Output logits{};
        auto glyphs = Locations(visible, 30., 16.);
        for (size_t i = 0; i < visible.size(); ++i) {
            const auto& g = glyphs[i];
            const int pos = static_cast<int>(g.x / 2);
            const int active = static_cast<int>(kAlphabet.find(g.symbol));
            for (int t = pos - 1; t <= pos + 1; ++t) {
                logits[active * kSteps + t] = 22.f;
                logits[kClasses * kSteps + t] = static_cast<float>((g.x - 2 * t - 1) / 4);
                logits[(kClasses + 2) * kSteps + t] = -12.f;
                const auto local = (kClasses + 3) * kSteps + t;
                logits[local + active * kSteps] = 16.f;
                if (i == suspect) logits[local + kAlphabet.find(alternative) * kSteps] = 16.f + boost;
            }
        }
        Line test;
        demand(test.Detect(logits), "cannot decode finite local evidence");
        return Decode(test.Glyphs());
    };
    demand(simulate(visible.size(), '_', 0).Text() == visible, "lost known pixels");
    for (size_t i = 0; i < visible.size(); ++i) {
        auto erased = simulate(i, '_', 18.f);
        erased.Check(true, -32, -7, true, -12, .99);
        demand(i < 9 ? !erased.valid : erased.valid && !erased.hasHeight,
               "printed an erased character at " + std::to_string(i));
    }
    for (size_t i : {0u, 3u, 4u, 6u}) {
        auto punctuation = simulate(i, '_', -.5f);
        demand(punctuation.NeedsCheck(), "weak punctuation bypassed verifier");
        punctuation.Check(false, 0, 0, false, 0, 0);
        demand(!punctuation.valid, "unconfirmed punctuation accepted");
    }
    auto competing = simulate(2, '8', 3.f);
    demand(competing.NeedsCheck(), "different strong local digit ignored");
    competing.Check(true, -38, -7, true, -12, .99);
    demand(!competing.valid, "alternative local digit substituted");
    auto competingHeight = simulate(9, '8', 3.f);
    demand(!competingHeight.hasHeight && competingHeight.NeedsCheck(), "unconfirmed local Z");
    competingHeight.Check(false, 0, 0, false, 0, 0);
    demand(competingHeight.Text() == "-32,-7", "unconfirmed Z affected XY");
    // A contrast edge can look like a sign to both heads. Also
    // require a separate read if an actual digit has weak local
    // identity under compression, or a suffix starts with a ghost.
    auto glint = Locations("-12142,-4576,-252", 30., 16.4);
    glint.front().score = .989;
    glint.front().local = .94;
    glint.front().blank = .06;
    auto glintCheck = Decode(glint);
    demand(glintCheck.NeedsCheck(), "a weak minus on a bright line went unchecked");
    glintCheck.Check(false, 0, 0, false, 0, 0);
    demand(!glintCheck.valid, "unconfirmed weak minus accepted");
    auto compressed = Locations("3036,-2332,3", 30., 16.4);
    compressed[3].score = .956;
    compressed[3].local = .19;
    compressed[3].blank = .07;
    demand(Decode(compressed).NeedsCheck(), "weak loop ignored");
    const std::string cutText = "8043,3338,-181";
    auto wrongEnd = Locations(cutText, 30., 16.);
    auto& ghost = wrongEnd[cutText.size()];
    ghost.score = .925;
    ghost.local = .56;
    ghost.blank = .08;
    auto shortHeight = Decode(wrongEnd);
    shortHeight.Check(true, 8043, 3338, true, -181, .99);
    demand(shortHeight.Text() == "8043,3338", "a weak first suffix cell proved a truncated Z");
    ghost.score = .97;
    ghost.local = .55;
    demand(!Decode(wrongEnd).hasHeight, "ambiguous local suffix supplied the end of Z");
    auto missingInterior = Locations("-6116,-185,-742", 30., 16.);
    missingInterior[3].score = .68;
    missingInterior[3].blank = .30;
    missingInterior[3].local = .58;
    auto reappeared = Decode(missingInterior);
    reappeared.Check(true, -6116, -185, true, -742, .99);
    demand(!reappeared.valid, "verification printed a likely erased digit");
    auto moving = Locations("7542,5996,69", 30., 16.);
    moving[3].conflict = .999;
    moving[8].conflict = .999;
    moving[8].score = .87;
    moving[8].local = .98;
    auto atDifferentTimes = Decode(moving);
    atDifferentTimes.Check(true, 7542, 5996, true, 69, .99);
    demand(!atDifferentTimes.valid, "weak digits mixed between changing X and Y");
    auto covered = Locations("182,13,42", 30., 16.);
    covered[3].score = .998;
    covered[3].local = .98;
    covered[3].ObserveContrast(240, 75. * 75.);
    auto contaminated = Decode(covered);
    demand(contaminated.weakXY && contaminated.NeedsCheck(), "high-contrast background supplied a separator");
    contaminated.Check(false, 0, 0, false, 0, 0);
    demand(!contaminated.valid, "unconfirmed high-contrast separator");
    covered[3].ObserveContrast(70, 16. * 16.);
    demand(!Decode(covered).NeedsCheck(), "ordinary foreground treated as a control");
    covered[7].score = .98;
    covered[7].ObserveContrast(185, 35. * 35.);
    auto hiddenByButton = Decode(covered);
    demand(hiddenByButton.weakZ && hiddenByButton.Text() == "182,13",
           "background affecting only height ignored");
    auto ambiguous = Locations("-62,47,-12", 30., 16.);
    ambiguous.front().local = .49;
    ambiguous.front().blank = .48;
    const auto initial = Decode(ambiguous);
    demand(initial.NeedsCheck(), "ambiguous sign lost");
    auto retry = initial;
    demand(!retry.ConfirmView(Decode(Locations("62,47,-12", 30., 16.))), "retry changed a sign");
    demand(!retry.ConfirmView(Decode(Locations("-62,47,12", 30., 16.))), "retry lost the height sign");
    demand(!retry.ConfirmView(initial), "two uncertain views confirmed one another");
    demand(retry.ConfirmView(Decode(Locations("-62,47,-12", 30., 16.))) &&
           retry.Text() == "-62,47,-12", "matching direct view failed");
    retry = initial;
    demand(retry.ConfirmView(Decode(Locations("-62,47,-14", 30., 16.))) &&
           retry.Text() == "-62,47" && !retry.hasHeight, "retry supplied a different height");
    ambiguous.back().conflict = 0.;
    ambiguous[9].conflict = .95;
    auto unclearEnd = Decode(ambiguous);
    demand(unclearEnd.ConfirmView(Decode(Locations("-62,47,-12", 30., 16.))) &&
           !unclearEnd.hasHeight, "retry manufactured an uncertain height");
    ambiguous[9].conflict = 0.;
    ambiguous[2].conflict = .98;
    auto mixed = Decode(ambiguous);
    demand(!mixed.ConfirmView(Decode(Locations("-62,47,-12", 30., 16.))),
           "a second view bypassed independent mixed-frame verification");
    ambiguous[2].score = .94;
    ambiguous[4].conflict = .998;
    demand(!Decode(ambiguous).valid, "two changing axes accepted on moderate evidence");
    // A weak dash or comma on a texture can be inferred by the older
    // recognizer too. Agreement cannot replace missing local support.
    for (size_t p : {0u, 5u, 6u, 10u}) {
        auto edge = Locations("-6116,-185,-742", 30., 16.);
        edge[p].score = .982;
        edge[p].local = .79;
        edge[p].blank = .20;
        auto gap = Decode(edge);
        gap.Check(true, -6116, -185, true, -742, .998);
        demand(!gap.valid, "a gap supplied punctuation after a second read");
    }
    auto smear = Locations("-14471,-1203,3001", 30., 16.);
    smear[10].score = .98;
    smear[10].local = .86;
    demand(Decode(smear).NeedsCheck(), "blurred digit with uncertain inner loop");
    auto shifting = Locations("7542,5996,69", 30., 16.);
    shifting[3].conflict = .93;
    shifting[8].conflict = .99;
    shifting[8].score = .94;
    demand(!Decode(shifting).valid, "two moving axes outside the strongest conflict band");
    shifting[3].conflict = 0.;
    shifting[8].conflict = .89;
    shifting[8].score = .79;
    demand(!Decode(shifting).valid, "weak digit in a changing row");
    shifting[8].conflict = 0.;
    shifting[8].score = .999;
    shifting[11].conflict = .88;
    shifting[11].score = .96;
    auto fadedHeight = Decode(shifting);
    fadedHeight.Check(true, 7542, 5996, true, 69, .999);
    demand(fadedHeight.Text() == "7542,5996", "weak height survived a mixed exposure");
    // Heavy compression can affect many cells a little without raising
    // any one of the ordinary double-exposure alarms.
    auto coarse = Locations("2867,1397,237", 30., 16.);
    coarse[1].conflict = .33;
    coarse[2].conflict = .23;
    coarse[8].conflict = .2;
    coarse[2].score = .98;
    auto dispersed = Decode(coarse);
    demand(!dispersed.valid || dispersed.NeedsCheck(), "dispersed compression passed unchecked");
    coarse[1].score = .98;
    auto manyUncertain = Decode(coarse);
    manyUncertain.Check(true, 2867, 1397, true, 237, .999);
    demand(!manyUncertain.valid, "common compression error overrode several doubtful digits");
    coarse[1].score = .999;
    coarse[2].score = .999;
    coarse[11].conflict = .14;
    coarse[11].local = .86;
    auto hazy = Decode(coarse);
    hazy.Check(true, 2867, 1397, true, 237, .995);
    demand(hazy.Text() == "2867,1397", "correlated errors filled a compressed height");
    coarse[1].conflict = coarse[8].conflict = 0.;
    coarse[2].score = .73;
    demand(!Decode(coarse).valid, "blurred digit with conflicting strokes passed");
    Output invalid{};
    invalid.back() = std::numeric_limits<float>::quiet_NaN();
    Line line;
    demand(!line.Detect(invalid), "non-finite model output accepted");
}
} // namespace FieldSamples
