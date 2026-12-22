import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import { viteSingleFile } from 'vite-plugin-singlefile';

// Everything is inlined so the built page opens from disk, offline.
export default defineConfig({
  plugins: [react(), viteSingleFile()],
  build: { outDir: 'dist' },
});
