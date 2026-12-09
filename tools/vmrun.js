// vmrun.js -- run a project in the REAL Scratch VM (headless) and print what it did.
//
// Use it to check that a generated .sb3 loads, and to compare against the C++
// that ir2cpp produces: run the same project here and in your binary with --dump,
// then compare the variable values.
//
//   cd tools && npm install scratch-vm        (once)
//   node vmrun.js project.sb3 [milliseconds to run, default 1500]
//
// Prints: SAY lines, every variable's final value, and sprite positions.
// ("No storage module" warnings are normal: costumes aren't rendered headless.)
const fs = require('fs');
const VM = require('scratch-vm');
async function main() {
  const file = process.argv[2];
  const vm = new VM();
  const errors = [];
  const origErr = console.error;
  await vm.loadProject(fs.readFileSync(file));
  console.log('loaded OK. targets:', vm.runtime.targets.map(t => t.getName()));
  vm.runtime.on('SAY', (t, type, text) => console.log('  SAY', t.getName(), JSON.stringify(text)));
  vm.runtime.on('PROJECT_RUN_STOP', () => {});
  vm.start();
  vm.greenFlag();
  const waitMs = parseInt(process.argv[3] || '1500');
  await new Promise(r => setTimeout(r, waitMs));
  vm.stopAll();
  const stage = vm.runtime.getTargetForStage();
  for (const t of vm.runtime.targets) {
    for (const v of Object.values(t.variables)) {
      console.log(`  var [${t.getName()}] ${v.name} =`, JSON.stringify(v.value));
    }
  }
  console.log('  sprite positions:', vm.runtime.targets.filter(t=>!t.isStage).map(t=>`${t.getName()}(${t.x},${t.y}) dir=${t.direction}`).join(' '));
  process.exit(0);
}
main().catch(e => { console.log('FAILED:', e && e.message || e); process.exit(1); });
