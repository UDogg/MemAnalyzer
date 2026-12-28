import { createContext, useContext, useEffect, useRef, useState } from 'react';

export function Panel({ id, title, badge, span, children }) {
  return (
    <section data-tour={id} className={`panel${span ? ` span${span}` : ''}`}>
      <div className="ph">
        <h2 className="ph-title">{title}</h2>
        {badge && <div className="ph-badge">{badge}</div>}
      </div>
      {children}
    </section>
  );
}

// Width of a chart's container, kept current across resizes.
export function useWidth() {
  const ref = useRef(null);
  const [width, setWidth] = useState(0);
  useEffect(() => {
    const observer = new ResizeObserver(([entry]) => setWidth(entry.contentRect.width));
    observer.observe(ref.current);
    return () => observer.disconnect();
  }, []);
  return [ref, width];
}

const TooltipContext = createContext(null);

export function TooltipProvider({ children }) {
  const [tip, setTip] = useState(null);
  return (
    <TooltipContext.Provider value={setTip}>
      {children}
      {tip && (
        <div className="tip on" style={{ left: Math.min(tip.x + 14, innerWidth - 320), top: tip.y - 10 }}>
          <div className="tip-h">{tip.title}</div>
          {tip.rows.map(([k, v]) => (
            <div className="tip-r" key={k}><span>{k}</span><span>{v}</span></div>
          ))}
        </div>
      )}
    </TooltipContext.Provider>
  );
}

// Returns props that show a tooltip while the pointer is over an element.
export function useTooltip() {
  const setTip = useContext(TooltipContext);
  return (title, rows) => ({
    onMouseMove: e => setTip({ x: e.clientX, y: e.clientY, title, rows }),
    onMouseLeave: () => setTip(null),
  });
}
