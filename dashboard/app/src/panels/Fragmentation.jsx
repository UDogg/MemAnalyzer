import { useState } from 'react';
import { line, curveStepAfter, scaleLinear } from 'd3';
import { blocksAt, fmtBytes } from '../trace.js';
import { useTooltip, useWidth } from '../ui.jsx';

const PER_ROW = 4096;   // address bytes per heap-map row
const ROW = 10;
const MAX_ROWS = 64;    // keep huge heaps drawable
const MAX_BLOCKS = 3000;

// Score over time, plus a map of the live blocks at the selected step.
export default function Fragmentation({ trace, frames }) {
  const [ref, width] = useWidth();
  const tip = useTooltip();
  // Start at the most fragmented step: usually the interesting one.
  const [step, setStep] = useState(() =>
    frames.reduce((best, f, i) => (f.score > frames[best].score ? i : best), 0));

  if (!frames.length) return <div className="empty-msg">No allocations in trace.</div>;
  const frame = frames[step];
  const blocks = blocksAt(trace, frame.step);

  const x = scaleLinear([0, frames.length - 1 || 1], [30, Math.max(30, width - 4)]);
  const y = scaleLinear([0, 1], [66, 6]);

  // Rows cover only the address ranges that ever hold a block.
  const rows = [...new Set(trace.events
    .filter(e => e.type === 'ALLOC' || e.type === 'REALLOC')
    .map(e => Math.floor(parseInt(e.addr, 16) / PER_ROW)))]
    .sort((a, b) => a - b).slice(0, MAX_ROWS);
  const rowOf = new Map(rows.map((row, i) => [row, i]));
  const drawn = blocks.filter(b => rowOf.has(Math.floor(b.start / PER_ROW))).slice(0, MAX_BLOCKS);
  const col = scaleLinear([0, PER_ROW], [0, width]);

  return (
    <div ref={ref}>
      <div className="frag-summary">
        <span>Score <b>{Math.round(frame.score * 100)}%</b></span>
        <span>Hole bytes <b>{fmtBytes(frame.holeBytes)}</b></span>
        <span>Largest hole <b>{fmtBytes(frame.largestHole)}</b></span>
        <span>Live blocks <b>{frame.liveCount}</b></span>
      </div>
      {width > 0 && (
        <>
          <svg width={width} height={72} role="img" aria-label="Fragmentation score over time">
            {[0, 0.5, 1].map(v => (
              <g key={v} className="axis" transform={`translate(0,${y(v)})`}>
                <line className="grid-line" x1={30} x2={width} />
                <text x={26} dy="0.32em" textAnchor="end">{v * 100}%</text>
              </g>
            ))}
            <path fill="none" stroke="var(--cyan)" strokeWidth={1.5}
              d={line().x((_, i) => x(i)).y(f => y(f.score)).curve(curveStepAfter)(frames)} />
            <line x1={x(step)} x2={x(step)} y1={0} y2={72} stroke="var(--amber)" />
          </svg>
          <input className="frag-slider" type="range" min={0} max={frames.length - 1} value={step}
            aria-label="Allocator step" onChange={e => setStep(Number(e.target.value))} />
          <div className="frag-map">
            <svg width={width} height={rows.length * (ROW + 2)} role="img" aria-label="Live blocks by address">
              {rows.map((row, i) => (
                <rect key={row} y={i * (ROW + 2)} width={width} height={ROW} fill="rgba(255,255,255,0.03)" />
              ))}
              {drawn.map(b => (
                <rect key={b.addr} x={col(b.start % PER_ROW)}
                  y={rowOf.get(Math.floor(b.start / PER_ROW)) * (ROW + 2)}
                  width={Math.max(2, col(b.size))} height={ROW} fill="var(--amber)"
                  {...tip('LIVE BLOCK', [['Addr', b.addr], ['Size', fmtBytes(b.size)], ['Site', b.site]])} />
              ))}
            </svg>
          </div>
          <div className="ts-sub">
            Step {step + 1} of {frames.length} ·
            {drawn.length < blocks.length && ` showing ${drawn.length} of ${blocks.length} blocks ·`} each row is {fmtBytes(PER_ROW)} of addresses ·
            score = 1 − largest hole ÷ all hole bytes
          </div>
        </>
      )}
    </div>
  );
}
