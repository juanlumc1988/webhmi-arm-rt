export function measure(dist: string): { files: { name: string; gzip: number }[]; total: number };
export function readBudget(file: string): number;
export function check(
  dist: string,
  budgetFile: string,
): { ok: boolean; lines: string[]; total: number; budget: number };
