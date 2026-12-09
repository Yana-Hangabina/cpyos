// One lock name for the USB-Serial device across every page on this origin.
//
// The installer (site/flash) and the debug console (site/debug) must never hold
// the port at the same time: on the Metalio the loser's open() resets the SoC,
// and a few of those in a row wedge the USB-Serial/JTAG peripheral until a power
// cycle. navigator.locks is per-origin, so both pages see this one lock.
export const SERIAL_LOCK = 'cpyos-serial-0x303a';

// Acquire if free; resolve to a release function. Rejects when another tab holds
// it, which the caller turns into a plain-language message.
export async function acquireSerialLock() {
  if (!navigator.locks) return () => {};
  return new Promise((resolve, reject) => {
    navigator.locks
      .request(SERIAL_LOCK, { ifAvailable: true }, (lock) => {
        if (!lock) {
          reject(new Error('另一个标签页正在使用串口（刷写或调试），请先关闭那个页面。'));
          return undefined;
        }
        return new Promise((release) => resolve(release));
      })
      .catch(reject);
  });
}