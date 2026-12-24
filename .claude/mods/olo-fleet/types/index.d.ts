export type FleetCheckState = 'SUCCESS' | 'FAILURE' | 'PENDING' | 'NONE'

/** working / idle / blocked / held / none, as `fleet.py status` labels a worktree's session. */
export type FleetSessionState = string

export type FleetSession = {
  name: string | null
  id: string
  kind: string | null
  /** busy, idle or blocked (fleet.py `session_status`). */
  status: string
}

export type FleetHold = {
  afterPrs: number[]
  note: string
}

export type FleetWorktree = {
  path: string
  /** The fleet slug: the branch without `feature/`, else the directory name. */
  name: string
  branch: string | null
  head: string
  /** Uncommitted files that are not disposable; null when unknown. */
  dirty: number | null
  session: FleetSession | null
  sessionState: FleetSessionState
  hold: FleetHold | null
}

export type FleetPr = {
  number: number
  title: string
  branch: string
  url: string
  isDraft: boolean
  mergeable: string
  checks: FleetCheckState
  failing: string[]
  running: number
  /** Unresolved review threads; null when GitHub did not answer (never read as 0). */
  unresolved: number | null
  /** fleet.py's estimated CI finish (ISO, from history medians); null or absent when unknown. */
  finish?: string | null
  /** Minutes of running CI a push now would throw away (the longest running check). */
  pushCost?: number
}

export type FleetCapacity = {
  working: number
  idle: number
  blocked: number
  /** Working and blocked sessions weighted by model (fleet.py MODEL_WEIGHTS). */
  load: number
  cap: number
}

export type FleetSlot = {
  name: string
  held: boolean
  worktree: string | null
  command: string | null
  acquired: string | null
}

export type FleetWaiter = {
  worktree: string
  command: string
  enqueued: string
  alive: boolean
}

export type FleetGpuClaim = {
  slug: string
  /** The worktree a side claim belongs to (`gpu claim --for`, #1920); absent when that is its own slug. */
  owner?: string
  /** Released with `--hold-for`: idle, reserved for the holder's next run (#1920). */
  reserved?: boolean
  /** A timing claim whose minutes start with `gpu start`, which has not run yet (#2158). */
  notStarted?: boolean
  kind: string
  minutes: number
  /** ISO time with fleet.py's local offset: since (holder) or the estimated start (queued). */
  at: string
}

export type FleetGpu = {
  holder: FleetGpuClaim | null
  /** A second `--shareable` correctness claim sharing the box; absent from an older fleet.py. */
  coHolder?: FleetGpuClaim | null
  next: FleetGpuClaim[]
}

export type FleetSnapshot = {
  takenAt: number
  base: string
  worktrees: FleetWorktree[]
  prs: FleetPr[]
  /** null when fleet.py could not read the build lock (its error is in `errors`). */
  slots: FleetSlot[] | null
  queue: FleetWaiter[]
  gpu: FleetGpu
  /** `fleet.py status` STANDING rows: what needs someone now. */
  standing: string[]
  errors: string[]
  /** Task sessions by state and their model-weighted load; absent from an older fleet.py. */
  capacity?: FleetCapacity | null
}

declare module 'claude-code' {
  interface PluginState {
    'olo-fleet': { snapshot: FleetSnapshot | null }
  }
}
