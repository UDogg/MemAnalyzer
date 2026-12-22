import { area, extent, line, curveStepAfter, scaleLinear } from 'd3';
import { fmtBytes, sample } from '../trace.js';
import { useTooltip, useWidth } from '../ui.jsx';

const H = 200;
const M = { left: 58, right: 16, top: 10, bottom: 28 };

export default function Timeline({ events, peak }) {
  const [ref, width] = useWidth();
  const points = sample(events, 1500);
  const tip = useTooltip();
  const w = Math.max(0, width - M.left - M.right);
  const h = H - M.top - M.bottom;
  const [t0, t1] = extent(events, e => e.ts);
  const x = scaleLinear([t0 ?? 0, t1 ?? 1], [0, w]);
  const y = scaleLinear([0, (peak || 1) * 1.12], [h, 0]);
  const shape = area().x(e => x(e.ts)).y0(h).y1(e => y(e.live_bytes)).curve(curveStepAfter);
  const edge = line().x(e => x(e.ts)).y(e => y(e.live_bytes)).curve(curveStepAfter);

  return (
    <div ref={ref}>
      {w > 0 && (
        <svg width={width} height={H} role="img" aria-label="Live heap bytes over time">
          <g transform={`translate(${M.left},${M.top})`}>
            {y.ticks(4).map(v => (
              <g key={v} className="axis" transform={`translate(0,${y(v)})`}>
                <line className="grid-line" x2={w} />
                <text x={-8} dy="0.32em" textAnchor="end">{fmtBytes(v)}</text>
              </g>
            ))}
            {x.ticks(7).map(v => (
              <g key={v} className="axis" transform={`translate(${x(v)},${h})`}>
                <line y2={4} />
                <text y={16} textAnchor="middle">{((v - t0) / 1000).toFixed(2)}ms</text>
              </g>
            ))}
            <path d={shape(points)} fill="var(--glow-a)" />
            <path d={edge(points)} fill="none" stroke="var(--amber)" strokeWidth={1.5} />
            {sample(events.filter(e => e.type === 'BUG'), 500).map(e => (
              <line key={e.seq} x1={x(e.ts)} x2={x(e.ts)} y2={h} strokeDasharray="2,6" opacity={0.5}
                stroke={e.bug === 'LEAK' ? 'var(--amber)' : 'var(--red)'} />
            ))}
            {sample(events.filter(e => e.type !== 'BUG'), 500).map(e => (
              <circle key={e.seq} cx={x(e.ts)} cy={y(e.live_bytes)} r={2.5}
                fill={e.type === 'FREE' ? 'var(--blue)' : e.type === 'REALLOC' ? 'var(--purple)' : 'var(--amber)'}
                {...tip(e.type, [['Addr', e.addr], ['Size', fmtBytes(e.size)],
                  ['Live heap', fmtBytes(e.live_bytes)], ['Site', e.site]])} />
            ))}
          </g>
        </svg>
      )}
    </div>
  );
}
