# Traffic review and conversion plan

**Review status: no traffic data accessed.** This workspace has no GitHub remote or connected GitHub analytics tool. Do not treat the recommendations below as measured user behavior.

## Data to collect from GitHub Insights

Export a consistent 28-day window and record:

- repository views and unique visitors;
- clone counts and unique cloners;
- top referring sites and paths;
- GitHub Pages views/referrers, if enabled;
- issue-template starts/submissions and Discussions activity, if available;
- stars/forks only as context, not as a proxy for successful first use.

Repeat after the next 28 days and compare the same weekdays and release cadence. If privacy-preserving site analytics are added later, disclose them and avoid collecting unnecessary personal data.

## Funnel to measure

1. Landing-page visit → Quick Start click.
2. Quick Start → terminal demo start/completion.
3. Demo → clone/download and a successful local build.
4. First build → issue, discussion, or useful compatibility report.

The repository cannot currently measure local build completion. A later feedback form or opt-in anonymous telemetry would require a separate privacy decision; do not add tracking by default.

## Current hypothesis (not a traffic finding)

The likely friction point is **visitor → first successful run**: a C++23 toolchain is required, and the project is a preview rather than a single downloadable cross-platform binary. The README now places a real terminal walkthrough near Quick Start, labels the preview clearly, and links to feature boundaries and a temporary-directory demo. This is a hypothesis-driven UX improvement, not an observed conversion result.

## Next review action

After the repo and Pages site are live, the owner should paste the 28-day traffic table here. Identify the largest drop-off using measured counts, change one CTA or setup step at a time, then compare the next window. Do not claim a “weakest conversion point” until the data supports it.
