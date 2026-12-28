import { useEffect, useState } from 'react';
import { TOPICS, TOUR, bugsFor, placeName } from './guide.js';

const find = id => document.querySelector(`[data-tour="${id}"]`);

function Tour({ onClose }) {
  const [steps] = useState(() => TOUR.filter(s => find(s.target)));
  const [i, setI] = useState(0);
  const step = steps[i];

  useEffect(() => {
    if (!step) return;
    const el = find(step.target);
    el.classList.add('tour-on');
    el.scrollIntoView({ behavior: 'smooth', block: 'start' });
    return () => el.classList.remove('tour-on');
  }, [step]);

  useEffect(() => {
    const onKey = e => e.key === 'Escape' && onClose();
    addEventListener('keydown', onKey);
    return () => removeEventListener('keydown', onKey);
  }, [onClose]);

  if (!step) return null;
  const last = i === steps.length - 1;
  return (
    <div className="tour-card" role="dialog" aria-label="Guided tour">
      <div className="tour-count">Step {i + 1} of {steps.length}</div>
      <h3>{step.title}</h3>
      <p aria-live="polite">{step.text}</p>
      <div className="filters">
        <button className="btn" disabled={i === 0} onClick={() => setI(i - 1)}>← Back</button>
        <button className="btn primary" onClick={() => (last ? onClose() : setI(i + 1))}>
          {last ? 'Finish' : 'Next →'}
        </button>
        {!last && <button className="btn" onClick={onClose}>Close</button>}
      </div>
    </div>
  );
}

export default function Guide({ trace, onShow }) {
  const [topicId, setTopic] = useState('basics');
  const [touring, setTouring] = useState(false);
  const topic = TOPICS.find(t => t.id === topicId);
  const total = trace.events.filter(e => e.type === 'BUG').length;
  const found = bugsFor(trace.events, topic);

  return (
    <section className="guide" aria-label="Start here">
      <div className="guide-head">
        <div>
          <h2>New here? Start with this.</h2>
          <p>
            A program asked for memory {trace.stats.total_allocs} times while we watched,
            and we caught {total} {total === 1 ? 'mistake' : 'mistakes'} in how it handled it.
          </p>
        </div>
        <button className="btn primary" onClick={() => setTouring(true)}>Take the tour</button>
      </div>

      <div className="filters" role="group" aria-label="Choose a topic">
        {TOPICS.map(t => (
          <button key={t.id} className={`btn${t.id === topicId ? ' primary' : ''}`}
            aria-pressed={t.id === topicId} onClick={() => setTopic(t.id)}>
            {t.label}
          </button>
        ))}
      </div>

      <div className="guide-body">
        <p><strong>Picture it:</strong> {topic.analogy}</p>
        <p><strong>Why it matters:</strong> {topic.why}</p>
        {topic.types.length > 0 && (
          <p>
            <strong>In this run:</strong>{' '}
            {found.length === 0 ? `no ${topic.term} was found.` : (
              <>
                {found.length} found (engineers call it a “{topic.term}”), in{' '}
                {[...new Set(found.map(b => placeName(b.site)))].slice(0, 3).join(', ')}.{' '}
                <button className="btn" onClick={() => onShow(found[0].bug)}>Show me</button>
              </>
            )}
          </p>
        )}
      </div>
      {touring && <Tour onClose={() => setTouring(false)} />}
    </section>
  );
}
