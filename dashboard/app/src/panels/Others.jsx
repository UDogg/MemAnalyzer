import { max, scaleBand, scaleLinear } from 'd3';
import { fmtBytes, hotspots, sizeBuckets } from '../trace.js';
import { useTooltip, useWidth } from '../ui.jsx';

export function Hotspots({ events }) {
  const sites = hotspots(events);
  return sites.map(s => (
    <div className="site-bar" key={s.site} title={`${s.site} — ${fmtBytes(s.bytes)}`}>
      <div className="site-name">{s.site}</div>
      <div className="site-track">
        <div className="site-fill" style={{ width: `${(100 * s.count) / sites[0].count}%` }} />
      </div>
      <div className="site-count">{s.count}</div>
    </div>
  ));
}

export function SizeDistribution({ events }) {
  const [ref, width] = useWidth();
  const tip = useTooltip();
  const buckets = sizeBuckets(events);
  const x = scaleBand(buckets.map(b => b.label), [0, width]).padding(0.3);
  const y = scaleLinear([0, max(buckets, b => b.count) || 1], [150, 16]);
  return (
    <div ref={ref}>
      {width > 0 && (
        <svg width={width} height={170} role="img" aria-label="Allocation size histogram">
          {buckets.map(b => (
            <g key={b.label} className="axis" {...tip(`${b.label} bytes`,
              [['Count', b.count], ['Total', fmtBytes(b.bytes)]])}>
              <rect x={x(b.label)} y={y(b.count)} width={x.bandwidth()} height={150 - y(b.count)}
                fill="var(--amber)" />
              <text x={x(b.label) + x.bandwidth() / 2} y={y(b.count) - 4} textAnchor="middle">
                {b.count || ''}
              </text>
              <text x={x(b.label) + x.bandwidth() / 2} y={164} textAnchor="middle">{b.label}</text>
            </g>
          ))}
        </svg>
      )}
    </div>
  );
}

export function Reallocs({ events }) {
  const list = events.filter(e => e.type === 'REALLOC').slice(-500);
  if (!list.length) return <div className="empty-msg">No realloc operations in trace.</div>;
  return (
    <div className="bug-scroll">
      <table className="bug-table">
        <thead><tr><th>From</th><th>To</th><th>Size</th><th>Change</th><th>Site</th></tr></thead>
        <tbody>
          {list.map(r => (
            <tr key={r.seq}>
              <td><span className="addr-mono">{r.old_ptr}</span></td>
              <td><span className="addr-mono">{r.addr}</span></td>
              <td>{fmtBytes(r.old_size)} → {fmtBytes(r.new_size)}</td>
              <td>{r.old_size ? `${Math.round((100 * r.new_size) / r.old_size)}%` : 'new'}</td>
              <td>{r.site}</td>
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}

export function EventLog({ events }) {
  const t0 = events[0]?.ts ?? 0;
  return (
    <div className="evlog">
      {events.length > 500 && <div>… {events.length - 500} earlier events not shown</div>}
      {events.slice(-500).map(e => (
        <div className="evlog-line" key={e.seq}>
          <span className="el-ts">{((e.ts - t0) / 1000).toFixed(2)}ms</span>
          <span className={`el-op ${e.type === 'REALLOC' ? 'R' : e.type[0]}`}>{e.type}</span>
          <span className="el-addr">{e.addr}</span>
          <span className="el-rest">{e.type === 'BUG' ? e.bug : fmtBytes(e.size)} {e.site}</span>
        </div>
      ))}
    </div>
  );
}
