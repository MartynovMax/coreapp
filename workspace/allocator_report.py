"""Render a standalone report from the allocator launcher's run data."""

from collections import defaultdict
from html import escape


COLORS = ("#1261a0", "#b55019", "#207850", "#8653a2", "#9b3c66", "#447878")
STYLE = """
:root { color-scheme: light; font: 16px/1.5 system-ui, sans-serif; color: #17283b; }
body { margin: 0; background: #f5f7fa; }
header, main { max-width: 70rem; margin: auto; padding: 1.25rem clamp(1rem, 4vw, 2.5rem); }
header { padding-top: 2.5rem; padding-bottom: 0; }
h1 { font-size: clamp(1.8rem, 5vw, 2.75rem); margin: 0; line-height: 1.14; }
h2, h3 { margin-top: 0; }
h3 { margin-bottom: .5rem; }
p { margin: .5rem 0 1rem; }
.card { padding: clamp(1rem, 3vw, 2rem); background: white; border: 1px solid #d8e1eb;
        border-radius: .8rem; margin-bottom: 1.25rem; }
.meta, .hint { color: #465b70; }
.bar-row { display: grid; grid-template-columns: minmax(9rem, 1fr) minmax(6rem, 2fr) max-content;
           align-items: center; gap: .75rem; margin: .75rem 0; }
.bar-label { overflow-wrap: anywhere; }
.track { height: .8rem; background: #edf2f7; border-radius: .35rem; position: relative; }
.fill { height: 100%; display: block; border-radius: .35rem; }
.reference { position: absolute; height: 1.1rem; top: -.15rem; border-left: 2px solid #17283b; }
.plot { margin: 1.75rem 0 0; }
.scroll { overflow-x: auto; }
svg { display: block; width: 100%; min-width: 36rem; max-width: 65rem; }
svg text { font: 13px system-ui, sans-serif; fill: #465b70; }
.grid { stroke: #d8e1eb; }
.legend { display: flex; flex-wrap: wrap; list-style: none; padding: 0; gap: .5rem 1rem; }
.key { display: inline-block; width: .7rem; height: .7rem; margin-right: .4rem; border-radius: 50%; }
details { margin: 1rem 0 0; }
summary { cursor: pointer; font-weight: 650; }
table { border-collapse: collapse; font-variant-numeric: tabular-nums; margin-top: .6rem; }
th, td { border-bottom: 1px solid #d8e1eb; padding: .4rem .65rem; text-align: left; }
td, .value { font-variant-numeric: tabular-nums; white-space: nowrap; }
@media (max-width: 36rem) {
  .bar-row { grid-template-columns: 1fr max-content; gap: .3rem .6rem; }
  .track { grid-column: 1 / -1; grid-row: 2; }
}
"""


def display_name(row):
    return escape(row.get("comparison_label", row["experiment_name"]))


def median_bars(runs, baseline_name=None):
    if baseline_name:
        baselines = [row for row, _ in runs if row["experiment_name"] == baseline_name]
    else:
        baselines = [row for row, _ in runs if row["allocator"] == "malloc"]
    if len(baselines) != 1:
        reason = "No matching baseline" if not baselines else "Multiple matching malloc scenarios"
        return f'<p class="hint">{reason}. The plot below shows absolute durations.</p>'

    baseline = baselines[0]["replay_median_ns"]
    ratios = [row["replay_median_ns"] / baseline for row, _ in runs]
    scale = max(ratios) * 1.08
    label = display_name(baselines[0]) if baseline_name else "malloc"
    bars = [f'<p class="hint">Replay time ÷ baseline replay time. Lower is faster. '
            f'The vertical mark shows {label} at 1.00×.</p>']
    for i, ((row, _), ratio) in enumerate(zip(runs, ratios)):
        name = display_name(row)
        color = COLORS[i % len(COLORS)]
        bars.append(f"""
        <div class="bar-row">
          <span class="bar-label">{name}</span>
          <div class="track" aria-hidden="true">
            <span class="fill" style="background:{color};width:{100 * ratio / scale:.4f}%"></span>
            <span class="reference" style="left:{100 / scale:.4f}%"></span>
          </div>
          <span class="value">{ratio:.2f}× · {row["replay_median_ns"] / 1e6:.3f} ms</span>
        </div>""")
    return "".join(bars)


def repetition_plot(runs):
    count = len(runs[0][1])
    top, bottom, left, right = 14, 234, 68, 756
    max_ms = max(max(samples) for _, samples in runs) / 1e6 * 1.05

    def x(index):
        return left + (right - left) * index / max(count - 1, 1)

    def y(ms):
        return bottom - (bottom - top) * ms / max_ms

    svg = ['<svg viewBox="0 0 780 284" role="img" '
           'aria-label="Steady replay duration in milliseconds by repetition">']
    for tick in range(5):
        value = max_ms * tick / 4
        height = y(value)
        svg.append(f'<line class="grid" x1="{left}" y1="{height:.2f}" '
                   f'x2="{right}" y2="{height:.2f}"/>'
                   f'<text x="{left - 9}" y="{height + 4:.2f}" text-anchor="end">{value:.3g}</text>')
    ticks = sorted({round((count - 1) * i / 5) for i in range(6)})
    for index in ticks:
        svg.append(f'<text x="{x(index):.2f}" y="{bottom + 21}" text-anchor="middle">{index + 1}</text>')
    svg.append('<text x="10" y="16">ms</text>'
               f'<text x="{(left + right) / 2}" y="278" text-anchor="middle">Repetition</text>')
    legend = []
    for i, (row, samples) in enumerate(runs):
        name = display_name(row)
        color = COLORS[i % len(COLORS)]
        coords = [(x(j), y(ns / 1e6)) for j, ns in enumerate(samples)]
        points = " ".join(f"{px:.2f},{py:.2f}" for px, py in coords)
        svg.append(f'<g stroke="{color}"><polyline points="{points}" fill="none" '
                   'stroke-width="1.5" opacity=".7"/>')
        for j, ((px, py), ns) in enumerate(zip(coords, samples), 1):
            svg.append(f'<circle cx="{px:.2f}" cy="{py:.2f}" r="3.1" fill="white">'
                       f'<title>{name} · repetition {j} · {ns / 1e6:.6f} ms</title></circle>')
        svg.append("</g>")
        legend.append(f'<li><span class="key" style="background:{color}" aria-hidden="true">'
                      f'</span>{name}</li>')
    svg.append("</svg>")
    return '<div class="scroll">' + "".join(svg) + '</div><ul class="legend">' + "".join(legend) + "</ul>"


def exact_samples(runs):
    names = "".join(f'<th scope="col">{display_name(row)}</th>' for row, _ in runs)
    samples = [values for _, values in runs]
    body = []
    for i, values in enumerate(zip(*samples), 1):
        cells = "".join(f"<td>{value:,}</td>" for value in values)
        body.append(f'<tr><th scope="row">{i}</th>{cells}</tr>')
    return ('<details><summary>All replay samples in nanoseconds</summary><div class="scroll">'
            f'<table><thead><tr><th scope="col">Repetition</th>{names}</tr></thead>'
            f'<tbody>{"".join(body)}</tbody></table></div></details>')



def retention_table(runs, groups, objects, survivors):
    if not groups:
        return ""
    rows = []
    for row, _ in runs:
        reserved = row["retained_reserved_bytes"]
        capacity = f"{reserved:,.0f}" if reserved is not None else "Unavailable"
        live = row["retained_live_bytes"]
        ratio = f"{reserved / live:,.1f}×" if reserved is not None and live else "—"
        rows.append(
            f'<tr><th scope="row">{display_name(row)}</th>'
            f'<td>{row["retained_live_objects"]:,}</td><td>{row["retained_live_bytes"]:,}</td>'
            f'<td>{capacity}</td><td>{ratio}</td></tr>'
        )
    return f"""
    <h3>Memory after partial cleanup</h3>
    <p class="hint">{groups:,} groups · {objects:,} objects at peak per group ·
    {survivors:,} survivors per group. The checkpoint is taken before the final releases.
    Reserved bytes are allocator-reported capacity. Unavailable means the allocator
    does not report capacity at this checkpoint.</p>
    <div class="scroll"><table><thead><tr><th scope="col">Allocator</th>
      <th scope="col">Live objects</th><th scope="col">Live requested bytes</th>
      <th scope="col">Retained reserved bytes (median)</th><th scope="col">Reserved ÷ live</th>
    </tr></thead><tbody>{"".join(rows)}</tbody></table></div>"""

def write_report(path, results, config):
    """Compare only scenarios that share the same workload and run settings."""
    scenarios = {scenario["name"]: scenario for scenario in config["scenarios"]}
    groups = defaultdict(list)
    for row, samples in results:
        scenario = scenarios[row["experiment_name"]]
        key = (scenario["workload"], scenario["lifetime"], row["seed"],
               row["warmup_iterations"], row["measured_repetitions"],
               scenario.get("retention_groups", 0), scenario.get("survivors_per_group", 0))
        groups[key].append((row, samples))

    sections = []
    for (workload, lifetime, seed, warmup, reps, count, survivors), runs in groups.items():
        profile = config["workload_profiles"][workload]
        settings = " · ".join(f"{escape(key.replace('_', ' '))} {escape(str(value))}"
                              for key, value in profile.items() if not count or key in ("size_min", "size_max"))
        sections.append(f"""
        <section class="card">
          <h2>{escape(workload)} / {escape(lifetime)}</h2>
          <p class="meta">Seed {escape(seed)} · {escape(warmup)} warmups · {escape(reps)} repetitions</p>
          <p class="meta">{settings}</p>
          <h3>Median relative to the baseline</h3>
          {median_bars(runs, config.get("comparison_baseline"))}
          <div class="plot">
            <h3>All measured repetitions</h3>
            {repetition_plot(runs)}
          </div>
          {retention_table(runs, count, profile["operation_count"], survivors)}
          {exact_samples(runs)}
        </section>""")

    metadata = results[0][0]
    environment = " · ".join(escape(metadata[key]) for key in ("os_name", "cpu_model", "build_type"))
    temporary = path.with_suffix(".tmp")
    temporary.write_text(f"""<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>CoreApp allocator benchmark</title>
  <style>{STYLE}</style>
</head>
<body>
<header>
  <h1>Allocator benchmark</h1>
  <p class="meta">{environment} · {len(results)} valid scenarios</p>
  <p>Timings cover replay of the precomputed Steady operations. Warmup, RampUp
     and BulkReclaim are outside the measured interval. Group retention charts
     time the allocation pass and report a separate memory checkpoint.</p>
</header>
<main>{"".join(sections)}</main>
</body>
</html>
""", encoding="utf-8")
    temporary.replace(path)
