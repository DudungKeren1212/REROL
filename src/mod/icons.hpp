#pragma once

// Original vector dice icons for the Rerolls HUD button.
namespace rerolls::icons {

inline constexpr char kNormalSvg[] = R"SVG(
<svg xmlns="http://www.w3.org/2000/svg" width="56" height="56" viewBox="0 0 56 56">
  <rect x="6" y="6" width="44" height="44" rx="10" fill="#1b1f24" fill-opacity="0.8" stroke="#e8edf2" stroke-width="2.5"/>
  <circle cx="19" cy="19" r="3.6" fill="#e8edf2"/>
  <circle cx="37" cy="19" r="3.6" fill="#e8edf2"/>
  <circle cx="28" cy="28" r="3.6" fill="#e8edf2"/>
  <circle cx="19" cy="37" r="3.6" fill="#e8edf2"/>
  <circle cx="37" cy="37" r="3.6" fill="#e8edf2"/>
</svg>
)SVG";

inline constexpr char kActiveSvg[] = R"SVG(
<svg xmlns="http://www.w3.org/2000/svg" width="56" height="56" viewBox="0 0 56 56">
  <rect x="6" y="6" width="44" height="44" rx="10" fill="#2d1b4e" fill-opacity="0.9" stroke="#c084fc" stroke-width="3"/>
  <circle cx="19" cy="19" r="3.6" fill="#c084fc"/>
  <circle cx="37" cy="19" r="3.6" fill="#c084fc"/>
  <circle cx="28" cy="28" r="3.6" fill="#c084fc"/>
  <circle cx="19" cy="37" r="3.6" fill="#c084fc"/>
  <circle cx="37" cy="37" r="3.6" fill="#c084fc"/>
</svg>
)SVG";

// Shown instead of the normal icon when the mod could not find the game's enchanting function
// (the reroll is disabled in that case, so the button is red).
inline constexpr char kFailSvg[] = R"SVG(
<svg xmlns="http://www.w3.org/2000/svg" width="56" height="56" viewBox="0 0 56 56">
  <rect x="6" y="6" width="44" height="44" rx="10" fill="#4a1414" fill-opacity="0.9" stroke="#ff5a5a" stroke-width="3"/>
  <circle cx="19" cy="19" r="3.6" fill="#ff5a5a"/>
  <circle cx="37" cy="19" r="3.6" fill="#ff5a5a"/>
  <circle cx="28" cy="28" r="3.6" fill="#ff5a5a"/>
  <circle cx="19" cy="37" r="3.6" fill="#ff5a5a"/>
  <circle cx="37" cy="37" r="3.6" fill="#ff5a5a"/>
  <path d="M12 12 L44 44 M44 12 L12 44" stroke="#ff5a5a" stroke-width="3" stroke-linecap="round" opacity="0.9"/>
</svg>
)SVG";

} // namespace rerolls::icons
