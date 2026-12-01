export function precompress(dist: string): {
  compressed: { name: string; original: number; gzip: number }[];
  skipped: { name: string; reason: string }[];
};
