import { useState } from 'react';
import { fmtBytes } from '../trace.js';

const META = {
  USE_AFTER_FREE: ['uaf', 'Use-After-Free'],
  DOUBLE_FREE: ['dbl', 'Double Free'],
  INVALID_FREE: ['inv', 'Invalid Free'],
  OVERFLOW: ['overflow', 'Heap Overflow'],
  UNDERFLOW: ['overflow', 'Heap Underflow'],
  LEAK: ['leak', 'Leak'],
};
const rank = b => (b.bug === 'LEAK' ? 1 : 0);

export default function BugReport({ events }) {
  const bugs = events.filter(e => e.type === 'BUG').sort((a, b) => rank(a) - rank(b));
  const [filter, setFilter] = useState(null);
  if (!bugs.length) return <div className="empty-msg">No bugs detected.</div>;

  const types = [...new Set(bugs.map(b => b.bug))];
  const active = types.includes(filter) ? filter : null;
  const shown = active ? bugs.filter(b => b.bug === active) : bugs;

  return (
    <>
      <div className="filters">
        {[null, ...types].map(t => (
          <button key={t ?? 'all'} className={`btn${active === t ? ' primary' : ''}`}
            aria-pressed={active === t} onClick={() => setFilter(t)}>
            {t ? META[t]?.[1] ?? t : 'All'} ({t ? bugs.filter(b => b.bug === t).length : bugs.length})
          </button>
        ))}
      </div>
      <div className="bug-scroll">
        <table className="bug-table">
          <thead><tr><th>Type</th><th>Address</th><th>Size</th><th>Site</th><th>Detail</th></tr></thead>
          <tbody>
            {shown.slice(0, 500).map(b => {
              const [cls, label] = META[b.bug] ?? ['inv', b.bug];
              return (
                <tr key={b.seq}>
                  <td><span className={`bt ${cls}`}>{label}</span></td>
                  <td><span className="addr-mono">{b.addr}</span></td>
                  <td>{b.size ? fmtBytes(b.size) : '—'}</td>
                  <td>{b.site}</td>
                  <td><div className="detail-txt">{b.detail}</div></td>
                </tr>
              );
            })}
          </tbody>
        </table>
        {shown.length > 500 && <div className="ts-sub">Showing 500 of {shown.length}</div>}
      </div>
    </>
  );
}
