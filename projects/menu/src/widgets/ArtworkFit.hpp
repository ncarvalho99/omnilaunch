#pragma once
// Aspect-preserving placement of artwork on a face of a different shape.
// Pure arithmetic so the host suite can verify it; IconGrid applies the results.
//
// Cover/Flow/Deck/Shelf faces are 2:3 portraits. Three kinds of artwork reach
// them and each needs its own rule, never a plain "fill the face":
//   * a portrait/any-shape COVER   -> cropToFill  (centre crop, no distortion)
//   * the native 256x256 ICON      -> containInFace (whole picture, letterboxed)
// Drawing the square icon with full-texture UVs across a 2:3 face is a 1.5x
// vertical stretch; that is what a clean install showed until the real cover
// had been downloaded.
namespace artfit {

struct Uv { float v[4]; };          // u0, v0, u1, v1

inline Uv cropToFill(int texW, int texH, float faceAspect /* w/h */ = 2.f / 3.f) {
    Uv uv{{0.f, 0.f, 1.f, 1.f}};
    if (texW <= 0 || texH <= 0 || faceAspect <= 0.f) return uv;
    const float texAspect = static_cast<float>(texW) / static_cast<float>(texH);
    if (texAspect > faceAspect * 1.01f) {
        const float keep = faceAspect / texAspect;
        uv.v[0] = 0.5f - keep * 0.5f;
        uv.v[2] = 0.5f + keep * 0.5f;
    } else if (texAspect < faceAspect * 0.99f) {
        const float keep = texAspect / faceAspect;
        uv.v[1] = 0.5f - keep * 0.5f;
        uv.v[3] = 0.5f + keep * 0.5f;
    }
    return uv;
}

// Fractions of the face (0..1 on each axis) occupied by the whole texture when it
// is shown at its own aspect ratio inside the face, centred. `inset` is the share
// of the limiting face dimension that the picture may use.
struct Span { float u0, v0, u1, v1; };

inline Span containInFace(int texW, int texH, float faceAspect /* w/h */ = 2.f / 3.f,
                          float inset = 0.88f) {
    Span s{0.f, 0.f, 1.f, 1.f};
    if (texW <= 0 || texH <= 0 || faceAspect <= 0.f || inset <= 0.f) return s;
    if (inset > 1.f) inset = 1.f;
    const float texAspect = static_cast<float>(texW) / static_cast<float>(texH);
    float uSpan, vSpan;
    if (texAspect >= faceAspect) {          // wider than the face: width limits
        uSpan = inset;
        vSpan = inset * faceAspect / texAspect;
    } else {                                // taller than the face: height limits
        vSpan = inset;
        uSpan = inset * texAspect / faceAspect;
    }
    s.u0 = 0.5f - uSpan * 0.5f; s.u1 = 0.5f + uSpan * 0.5f;
    s.v0 = 0.5f - vSpan * 0.5f; s.v1 = 0.5f + vSpan * 0.5f;
    return s;
}

} // namespace artfit
