// Plain-language content for the guide. No React or DOM, so it can be tested.

export const TOPICS = [
  {
    id: 'basics', label: 'What is this?', types: [],
    analogy: 'Think of a coat check. A program hands in a request, gets a numbered hook for its things, and should give the ticket back when it is done.',
    why: 'Programs written in C manage these hooks by hand. This tool stands at the counter, writes down every ticket, and notices when something goes wrong.',
  },
  {
    id: 'leak', label: 'Forgotten memory', types: ['LEAK'], term: 'memory leak',
    analogy: 'Borrowing library books and never returning them. One is harmless; keep going and the shelves are empty.',
    why: 'A program that leaks grows slower and heavier the longer it runs, until it or the whole computer stalls.',
  },
  {
    id: 'uaf', label: 'Using what was returned', types: ['USE_AFTER_FREE'], term: 'use-after-free',
    analogy: 'Keeping the key after moving out, then walking back in. Someone else may live there now.',
    why: 'The program reads or overwrites data that is no longer its own. It is a common route for attackers to take control.',
  },
  {
    id: 'double', label: 'Returning it twice', types: ['DOUBLE_FREE'], term: 'double free',
    analogy: 'Handing the same coat ticket in twice. The attendant may now give that hook to two people.',
    why: 'The bookkeeping of memory gets corrupted, and the crash often appears much later, somewhere unrelated.',
  },
  {
    id: 'overflow', label: 'Writing past the end', types: ['OVERFLOW', 'UNDERFLOW'], term: 'buffer overflow',
    analogy: 'Writing an address too long for the form, so it spills into the next person’s boxes.',
    why: 'Neighbouring data is silently damaged. Many well-known security holes began exactly this way.',
  },
  {
    id: 'invalid', label: 'Returning the wrong thing', types: ['INVALID_FREE'], term: 'invalid free',
    analogy: 'Handing the coat check a ticket you drew yourself.',
    why: 'The program asks to give back something it was never given, which can crash it on the spot.',
  },
];

export const bugsFor = (events, topic) =>
  events.filter(e => e.type === 'BUG' && topic.types.includes(e.bug));

// "malloc@make_node+0x1f" reads better as just "make_node".
export const placeName = site => site.replace(/^\w+@/, '').replace(/\+0x[0-9a-f]+$/, '');

// `target` is a panel id; steps whose panel is not on the page are skipped.
export const TOUR = [
  { target: 'summary', title: 'The scoreboard',
    text: '“Total allocs” counts how often the program asked for memory. “Freed” counts how often it gave some back. “Bugs” is the number of mistakes caught.' },
  { target: 'timeline', title: 'Memory over time',
    text: 'The line shows how much memory the program is holding. Up means it borrowed more, down means it returned some. Red dashed lines mark mistakes.' },
  { target: 'fragmentation', title: 'Gaps between things',
    text: 'Like a car park where the free spaces are scattered. There may be room in total, but not side by side for something large. Drag the slider to replay it.' },
  { target: 'bugs', title: 'The mistakes',
    text: 'One row per mistake: what kind it was and which part of the program is responsible. The buttons above the table show one kind at a time.' },
  { target: 'hotspots', title: 'Who asks the most',
    text: 'The parts of the program that request memory most often. A good place to look when a program feels heavy.' },
  { target: 'events', title: 'The diary',
    text: 'Every single request and return, in order. Engineers use it to retrace exactly what happened.' },
];
