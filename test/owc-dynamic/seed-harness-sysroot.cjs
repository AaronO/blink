const fs = require('node:fs');

const realMkdtempSync = fs.mkdtempSync;

fs.mkdtempSync = function patchedMkdtempSync(...args) {
  const root = realMkdtempSync.apply(this, args);
  const sysroot = process.env.BLINK_NODE_HARNESS_SYSROOT;
  if (sysroot) {
    fs.cpSync(sysroot, root, {
      recursive: true,
      dereference: false,
      force: true,
      errorOnExist: false,
    });
  }
  return root;
};
