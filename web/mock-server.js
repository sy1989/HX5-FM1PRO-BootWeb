/* 本地模拟后台：仅用于浏览器预览 BootWeb 页面 UI，不写任何设备。
 * 用法：node web/mock-server.js  然后浏览器打开 http://localhost:8123
 * 加 ?view=parts 自动切到「分区刷写」视图，方便查看右上角三个新按钮。 */
const http = require('http');
const fs = require('fs');
const path = require('path');

const ROOT = __dirname;
const PORT = 8123;

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.svg': 'image/svg+xml',
};

const BOOTCMD = 'nand read 0x89200000 0x1700000 0x280000; bootm 0x89200000';
let O_CHAIN = 'nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000';
/* 分区布局模拟: 'auto' 按 ?model 决定, 'std'/'telecom' 手动覆盖(仅内存)。 */
let PT_MANUAL = 'auto';

/* ?model=telecom 模拟电信 vid=91 的分区布局, 便于核对网页分区卡片渲染。
 * (在 /api/info 请求处理处按 query 动态选择, 见下方 server 回调用途。) */
const PARTS_STD = [
  { idx: 0,  name: 'u-boot',         size: 3145728,  off: 0x0000000 },
  { idx: 1,  name: 'others',         size: 2097152,  off: 0x0300000 },
  { idx: 2,  name: 'parameter tags', size: 2097152,  off: 0x0500000 },
  { idx: 3,  name: 'wlan',           size: 2097152,  off: 0x0700000 },
  { idx: 4,  name: 'usercfg',        size: 8388608,  off: 0x0900000 },
  { idx: 5,  name: 'middle',         size: 6291456,  off: 0x1100000 },
  { idx: 6,  name: 'kernel1',        size: 41943040, off: 0x1700000 },
  { idx: 7,  name: 'kernel2',        size: 41943040, off: 0x3f00000 },
  { idx: 8,  name: 'osgi1',          size: 52428800, off: 0x6700000 },
  { idx: 9,  name: 'osgi2',          size: 52428800, off: 0x9900000 },
  { idx: 10, name: 'plugin_data',    size: 55662720, off: 0xcb00000 },
];
/* 电信 vid=91: framework/framework1/dbus 在前, kernel1=mtd9 48M, kernel2=mtd10 48M */
/* mtd 号序≠地址序：mtd5 framework@0x7700000 在地址上排在 mtd8 dbus@0x1500000 之后。
   off 用于网页按物理地址升序显示, idx 仍是真实 mtd 索引供 ?mtd= 备份/刷写。 */
const PARTS_TELECOM = [
  { idx: 0,  name: 'u-boot',         size: 3145728,  off: 0x0000000 },
  { idx: 1,  name: 'others',         size: 2097152,  off: 0x0300000 },
  { idx: 2,  name: 'parameter tags', size: 4194304,  off: 0x0500000 },
  { idx: 3,  name: 'wlan',           size: 4194304,  off: 0x0900000 },
  { idx: 4,  name: 'usercfg',        size: 8388608,  off: 0x0d00000 },
  { idx: 5,  name: 'framework',      size: 16777216, off: 0x7700000 },
  { idx: 6,  name: 'framework1',     size: 16777216, off: 0x8700000 },
  { idx: 7,  name: 'dbus',           size: 2097152,  off: 0x1500000 },
  { idx: 8,  name: 'kernel1',        size: 50331648, off: 0x1700000 },
  { idx: 9,  name: 'kernel2',        size: 50331648, off: 0x4700000 },
  { idx: 10, name: 'plugin_data',    size: 109051904, off: 0x9700000 },
];
/* 联通 vid=141 (产品串 ZXHN G7610): mtd 号序=地址序, 内核 48M, 11 分区 */
const PARTS_UNICOM = [
  { idx: 0,  name: 'u-boot',         size: 3145728,  off: 0x0000000 },
  { idx: 1,  name: 'others',         size: 2097152,  off: 0x0300000 },
  { idx: 2,  name: 'parameter tags', size: 2097152,  off: 0x0500000 },
  { idx: 3,  name: 'wlan',           size: 2097152,  off: 0x0700000 },
  { idx: 4,  name: 'usercfg',        size: 8388608,  off: 0x0900000 },
  { idx: 5,  name: 'middle',         size: 6291456,  off: 0x1100000 },
  { idx: 6,  name: 'kernel1',        size: 50331648, off: 0x1700000 },
  { idx: 7,  name: 'kernel2',        size: 50331648, off: 0x4700000 },
  { idx: 8,  name: 'framework',      size: 16777216, off: 0x7700000 },
  { idx: 9,  name: 'framework1',     size: 16777216, off: 0x8700000 },
  { idx: 10, name: 'plugin_data',    size: 109051904, off: 0x9700000 },
];
const info = {
  model: 'HX5-FM1Pro',
  version: 'v2.0.6P2T3-bootweb',
  ubi_ready: true,
  fw_ok: true,
  oem_k1_ok: true,
  kernel_bytes: 0,
  bad_blocks: 0,
  avg_ec: 3,
  parts: PARTS_STD,
};

const layout = {
  ok: true,
  locked: 'auto',
  kern_start: 184,
  kern_blocks: 320,
  ubi_start: 824,
  ubi_blocks: 1224,
  ubi_mb: 153,
  boot: 'ram',
  k1_fit: 1,
  kernel_read: 'rawfit',
  kern_rec_start: 24117248,   // 0x1700000
  kern_rec_len: 41943040,     // 40 MiB
};

const state = {
  mode: 0,
  layout_lock: 0,
  ubi_rebuilt: false,
  kernel_read: 'rawfit',
  kern_start: 24117248,
  kern_len: 41943040,
  installed: 'rawfit',
  oem_k1_ok: false,
  fw_ok: false,
  kernel_loaded: false,
  o_has_bootm: true,
  ubi_start_blk: 824,
  ubi_blocks: 1224,
  kern_start_blk: 184,
  kern_blocks: 320,
  mac_valid: true,
  mac: '00:29:47:00:00:32',
  sn: 'HX5FM1PRO0123456789',
  delegate: false,
  env_crc_ok: true,
  bootcmd: BOOTCMD,
  o: O_CHAIN,
};

const envLines = [
  'bootcmd=' + BOOTCMD,
  'o=' + O_CHAIN,
  'boff=0x1c0000',
  'kstart=0x1700000',
  'klen=0x2800000',
  'kmode=rawfit',
  'ethaddr=00:29:47:00:00:32',
  'ipaddr=192.168.1.1',
  'serverip=192.168.1.100',
  'bootdelay=1',
  'ethact=none',
  'mtdparts=spi-nand:3m(u-boot)ro,2m(others),2m(parameter),2m(wlan),8m(usercfg),6m(middle),40m(kernel1),40m(kernel2),50m(osgi1),50m(osgi2),53m(plugin_data)',
];
const envText = envLines.join('\n') + '\n';

function send(res, code, type, body) {
  res.writeHead(code, { 'Content-Type': type, 'Cache-Control': 'no-store' });
  res.end(body);
}
function json(res, obj) { send(res, 200, 'application/json; charset=utf-8', JSON.stringify(obj)); }
function text(res, s) { send(res, 200, 'text/plain; charset=utf-8', s); }

function mockEffLayout(u) {
  if (PT_MANUAL !== 'auto') return PT_MANUAL;
  const m = u.searchParams && u.searchParams.get('model');
  if (m === 'telecom') return 'telecom';
  if (m === 'unicom') return 'unicom';
  return 'std';
}
function handleApi(req, res, u, p) {
  const m = req.method;
  if (m === 'GET' && p === '/api/info') {
    const lay = mockEffLayout(u);
    const parts = lay === 'telecom' ? PARTS_TELECOM : (lay === 'unicom' ? PARTS_UNICOM : PARTS_STD);
    return json(res, Object.assign({}, info, {
      model: lay === 'telecom' ? 'G7615 电信版' : (lay === 'unicom' ? 'G7615 联通版' : info.model),
      parts: parts,
      pt_layout: lay,
      pt_vid: lay === 'telecom' ? 91 : (lay === 'unicom' ? 141 : 155),
      pt_manual: PT_MANUAL !== 'auto',
    }));
  }
  if (m === 'POST' && p === '/api/ptable') {
    const v = u.searchParams && u.searchParams.get('set');
    if (v !== 'auto' && v !== 'std' && v !== 'telecom' && v !== 'unicom')
      return json(res, { ok: false, msg: '无效的分区布局参数' });
    PT_MANUAL = v;
    const lay = (v === 'auto') ? mockEffLayout(u) : v;
    return json(res, { ok: true, pt_layout: lay,
      pt_vid: lay === 'telecom' ? 91 : (lay === 'unicom' ? 141 : 155), pt_manual: v !== 'auto',
      msg: '[模拟] 分区布局已切换（仅内存预览）' });
  }
  if (m === 'GET' && p === '/api/layout') return json(res, layout);
  if (m === 'GET' && p === '/api/state') return json(res, state);
  if (m === 'GET' && p === '/api/o') return json(res, { ok: true, env_crc_ok: true, o: O_CHAIN });
  if (m === 'GET' && p === '/api/env/text') return text(res, envText);
  if (m === 'GET' && p === '/api/env') {
    const vars = envLines.map(function (l) {
      const k = l.indexOf('=');
      return k < 0 ? { k: l, v: '' } : { k: l.slice(0, k), v: l.slice(k + 1) };
    });
    return json(res, { ok: true, env_crc_ok: true, count: vars.length, vars: vars });
  }
  if (m === 'GET' && p.indexOf('/api/backup?mtd=') === 0) {
    return send(res, 200, 'application/octet-stream', Buffer.alloc(4096, 0xff));
  }

  if (m === 'POST') {
    if (req.headers['content-type']) req.resume(); // drain body
    if (p === '/api/o') {
      let chunks = [];
      req.on('data', c => chunks.push(c));
      req.on('end', () => {
        const v = Buffer.concat(chunks).toString('utf8').replace(/[\r\n]+$/, '');
        if (v) O_CHAIN = v;
        return json(res, { ok: true, msg: '[模拟] 自定义运行链已写入（仅内存预览），重新读取可见' });
      });
      return;
    }
    if (p === '/api/restore_boot_oem')
      return json(res, { ok: true, msg: '[模拟] 已把 o 链复位为安装时状态（仅进 BootWeb），请点左侧「重启」' });
    if (p.indexOf('/api/restore_oem_boot') === 0)
      return json(res, { ok: true, msg: '[模拟] 已卸载 BootWeb：删除自有 env，按勾选还原 bootzpon 劫持，正在重启' });
    if (p === '/api/syzygy_restore')
      return json(res, { ok: true, msg: '[模拟] Syzygy 引导恢复/全新安装完成（镜像窗口 + env 已重建），设备正在重启' });
    if (p === '/api/reboot')
      return json(res, { ok: true, msg: '[模拟] 设备正在重启' });
    if (p === '/api/boot_installed')
      return json(res, { ok: true, msg: '[模拟] 正在退出恢复台并启动系统（不重启）' });
    if (p.indexOf('/api/flash_commit') === 0)
      return json(res, { ok: true, msg: '[模拟] 写入完成，请重启验证' });
    if (p === '/api/clear_overlay')
      return json(res, { ok: true, msg: '[模拟] overlay 已清空' });
    return json(res, { ok: true, msg: '[模拟] 操作完成（未实际写设备）' });
  }
  return json(res, { ok: false, msg: 'unknown api ' + p });
}

const INJECT = [
  '<script>',
  'document.title="设备恢复（模拟后台预览）";',
  'var vpParts=location.search.indexOf("view=parts")>=0;',
  'setTimeout(function(){try{if(vpParts&&$("vParts"))switchView("vParts");',
  'logLine("[模拟后台] 已连接：这是静态预览，所有写入按钮只演示 UI，不会真正擦写设备。");',
  '}catch(e){}},150);',
  '</script>',
].join('');

const server = http.createServer(function (req, res) {
  let u;
  try { u = new URL(req.url, 'http://localhost'); }
  catch (e) { return send(res, 400, 'text/plain', 'bad url'); }
  const p = u.pathname;

  if (p.indexOf('/api/') === 0) return handleApi(req, res, u, p);

  let rel = (p === '/' ? '/index.html' : p);
  let fp = path.normalize(path.join(ROOT, rel));
  if (fp.indexOf(ROOT) !== 0) return send(res, 403, 'text/plain', 'forbidden');
  let data;
  try {
    if (!fs.statSync(fp).isFile()) throw new Error('not file');
    data = fs.readFileSync(fp);
  } catch (e) {
    return send(res, 404, 'text/plain', 'not found: ' + rel);
  }
  if (fp.slice(-10).toLowerCase() === 'index.html') {
    let html = data.toString('utf8');
    html = html.replace('</html>', INJECT + '</html>');
    data = Buffer.from(html, 'utf8');
  }
  send(res, 200, MIME[path.extname(fp)] || 'application/octet-stream', data);
});

server.listen(PORT, '127.0.0.1', function () {
  console.log('mock server ready: http://localhost:' + PORT);
});
