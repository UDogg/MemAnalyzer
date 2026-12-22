import { createRoot } from 'react-dom/client';
import App from './App.jsx';
import './styles.css';

// scripts/embed_demo.py fills this tag with a real engine run.
const demo = JSON.parse(document.getElementById('demo-trace').textContent);

createRoot(document.getElementById('root')).render(<App demo={demo} />);
