import { useMemo, useState } from 'react';
import { parseTrace, replay, fmtBytes } from './trace.js';
import { Panel, TooltipProvider } from './ui.jsx';
import Timeline from './panels/Timeline.jsx';
import BugReport from './panels/BugReport.jsx';
import Guide from './Guide.jsx';
import Fragmentation from './panels/Fragmentation.jsx';
import { Hotspots, SizeDistribution, Reallocs, EventLog } from './panels/Others.jsx';

function Stat({ label, value, color, sub }) {
  return (
    <div className="ts-cell">
      <div className="ts-label">{label}</div>
      <div className={`ts-val ${color}`}>{value}</div>
      <div className="ts-sub">{sub}</div>
    </div>
  );
}

function Header({ trace, demo, onLoad, onDemo }) {
  const s = trace?.stats;
  const bugs = trace?.events.filter(e => e.type === 'BUG') ?? [];
  const leaks = bugs.filter(b => b.bug === 'LEAK').length;
  return (
    <div className="topbar">
      <div className="topbar-brand">
        <div>
          <div className="brand-sigil">MEM<br />ANALYZER</div>
          <div className="brand-sub">v2.0 · <span>PSU Systems</span><br />Introspection Engine</div>
        </div>
      </div>
      <div className="topbar-stats" data-tour="summary">
        <Stat label="Total Allocs" color="amber" value={s?.total_allocs ?? '—'}
          sub={s && fmtBytes(s.total_bytes_allocated)} />
        <Stat label="Freed" color="green" value={s?.total_frees ?? '—'}
          sub={s && s.total_allocs > 0 && `${Math.round(100 * s.total_frees / s.total_allocs)}% freed`} />
        <Stat label="Leaked" color="red" value={s ? leaks : '—'}
          sub={s && `${fmtBytes(s.current_live_bytes)} live at exit`} />
        <Stat label="Bugs" color="red" value={s?.bugs_detected ?? '—'}
          sub={[...new Set(bugs.map(b => b.bug))].join(' · ')} />
        <Stat label="Peak Heap" color="blue" value={s ? fmtBytes(s.peak_live_bytes) : '—'}
          sub={s && `${s.total_reallocs} reallocs`} />
        <Stat label="Canary Hits" color="purple" value={s?.canary_violations ?? '—'}
          sub="overflow · underflow" />
      </div>
      <div className="topbar-controls">
        <button className="btn primary" onClick={onDemo} disabled={!demo}>▶ Demo</button>
        <label className="btn">
          Load JSON
          <input type="file" accept=".json" onChange={onLoad} />
        </label>
      </div>
    </div>
  );
}

export default function App({ demo }) {
  const [trace, setTrace] = useState(demo);
  const [error, setError] = useState(null);
  const [bugFilter, setBugFilter] = useState(null);
  const frames = useMemo(() => (trace ? replay(trace) : []), [trace]);

  async function load(e) {
    const file = e.target.files[0];
    e.target.value = '';          // allow reloading the same file
    if (!file) return;
    try {
      setTrace(parseTrace(await file.text()));
      setError(null);
    } catch (err) {
      setError(`Could not load ${file.name}: ${err.message}`);
    }
  }

  // Jump to the bug table, showing one kind of bug.
  function showBugs(type) {
    setBugFilter(type);
    document.querySelector('[data-tour="bugs"]')?.scrollIntoView({ behavior: 'smooth' });
  }

  return (
    <TooltipProvider>
      <div className="shell">
        <Header trace={trace} demo={demo} onLoad={load}
          onDemo={() => { setTrace(demo); setError(null); }} />
        <div className="statusbar">
          <div className="sb-item live">
            <span className="sb-dot" />
            <span>{trace ? `${trace.events.length} events · trace loaded` : 'No trace loaded'}</span>
          </div>
          <div className="sb-item">Engine: <span>malloc interposition + shadow heap</span></div>
          <div className="sb-item">Canary: <span>0xDEADBEEFCAFEBABE</span></div>
          {error && <div className="sb-item error" role="alert">{error}</div>}
        </div>

        {trace?.truncated && (
          <div className="notice">This trace ended early (crash or kill), so it has no leak report.</div>
        )}
        {trace?.stats.untracked_allocs > 0 && (
          <div className="notice">{trace.stats.untracked_allocs} allocations were not checked.</div>
        )}

        {location.protocol.startsWith('http') && (
          <nav className="runs">
            <a href="./">Userspace run</a> · <a href="kernel.html">Kernel run</a>
          </nav>
        )}
        {trace?.stats.guard_mode > 0 && (
          <div className="notice">Recorded in guard mode: blocks sit on separate pages, so the fragmentation view is hidden.</div>
        )}

        {!trace ? (
          <div className="empty-msg">Load a memtrace.json produced by the engine.</div>
        ) : (
          <>
          <Guide key={trace.events[0]?.ts} trace={trace} onShow={showBugs} />
          <div className="grid">
            <Panel id="timeline" span={3} title="Heap Timeline — Live Bytes Over Execution">
              <Timeline events={trace.events} peak={trace.stats.peak_live_bytes} />
            </Panel>
            {!(trace.stats.guard_mode > 0) && (
              <Panel id="fragmentation" span={3} title="Heap Fragmentation" badge="instrumented heap">
                <Fragmentation key={trace.events[0]?.ts} trace={trace} frames={frames} />
              </Panel>
            )}
            <Panel id="bugs" span={2} title="Bug Report — Classified Defects">
              <BugReport events={trace.events} filter={bugFilter} onFilter={setBugFilter} />
            </Panel>
            <Panel id="hotspots" title="Allocation Hotspots" badge="by call site">
              <Hotspots events={trace.events} />
            </Panel>
            <Panel title="Size Distribution" badge="histogram">
              <SizeDistribution events={trace.events} />
            </Panel>
            <Panel span={2} title="Realloc Pressure" badge="growth patterns">
              <Reallocs events={trace.events} />
            </Panel>
            <Panel id="events" span={3} title="Raw Event Stream" badge={`${trace.events.length} events`}>
              <EventLog events={trace.events} />
            </Panel>
          </div>
          </>
        )}
      </div>
    </TooltipProvider>
  );
}
