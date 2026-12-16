// One writer for the store concurrency test in adapter.test.ts: one process, as one hook is. Each
// round opens the store afresh (a new hook), reads the shared ledger, appends one run and writes
// the ledger back, as olo-evidence records a run. Arguments: the store module's URL, the store
// directory, this writer's number and its rounds. Prints each run's id once it is written. The
// test kills some writers at random moments, as Codex kills a hook at its timeout.

const [moduleUrl = '', dir = '', who = '', rounds = '0'] = process.argv.slice(2)
const { RecordStore } = (await import(moduleUrl)) as {
  RecordStore: new (dir: string) => { get(key: string): Promise<unknown>; set(key: string, value: unknown): Promise<void> }
}

type Ledger = { runs: unknown[]; visuals: unknown[] }

for (let i = 0; i < Number(rounds); i++) {
  const store = new RecordStore(dir)
  const ledger = ((await store.get('ledger')) as Ledger | undefined) ?? { runs: [], visuals: [] }
  // All of one writer's runs share a key (its config), and alternate: a pass, then a failure, and
  // so on. They share one `at` too, so the order the store keeps decides which run is the latest.
  const state = i % 2 === 0 ? 'passed' : 'failed'
  const run = { id: `${who}-${i}`, at: 1, kind: 'test', command: 'x', config: `w${who}`, scope: 'X.*', logPath: null, captured: { state, detail: '', failed: [], ran: 1, skipped: 0 } }
  await store.set('ledger', { ...ledger, runs: [...ledger.runs, run] })
  process.stdout.write(`${run.id}\n`)
}
