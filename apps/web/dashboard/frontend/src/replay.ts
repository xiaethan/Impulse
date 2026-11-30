export type ReplaySample = {
  dt: number;
  raw: number;
  angle: number | null;
};

const windowMs = 15000;

export function replayDuration(samples: ReplaySample[]) {
  return samples.reduce((sum, sample) => sum + sample.dt, 0);
}

export function replayFrame(samples: ReplaySample[], elapsedMs: number, duration: number) {
  const elapsed = Math.max(0, elapsedMs);
  let cursor = 0;
  const points: Array<[number, number]> = [];
  let angle: number | null = null;
  for (const sample of samples) {
    cursor += sample.dt;
    if (cursor > elapsed) {
      break;
    }
    if (cursor >= elapsed - windowMs) {
      points.push([cursor, sample.raw]);
    }
    angle = sample.angle;
  }
  return {
    points,
    now: Math.min(elapsed, duration),
    angle,
    done: samples.length === 0 || elapsed >= duration,
  };
}
