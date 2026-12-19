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

const BOOTCMD = 'bootm 0x88000240#conf@132SG';
/* 5 种合法 o 链模板（与 bootweb/ubi_flash.c build_ochain 一致）。读取方式与
 * bootm 位置不单独记录，始终从当前 O_CHAIN 形态推断。 */
const O_TPL = {
  'post+ochain': 'nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000; nand read 0x88000000 $(kstart) $(klen); setenv bootargs; bootm 0x88000000',
  'pre+ochain': 'mw.l 0x88000000 0; nand read 0x88000000 $(kstart) $(klen); nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000; setenv bootargs; bootm 0x88000000',
  'pre+bootweb': 'setenv bootargs; mw.l 0x88000000 0; nand read 0x88000000 $(kstart) $(klen); nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000',
  'web+ochain': 'nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000; setenv bootargs; bootm 0x88000000',
  'web+bootweb': 'setenv bootargs; nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000',
};
let O_CHAIN = O_TPL['post+ochain'];
function oMode() {
  for (const k in O_TPL) {
    if (O_TPL[k] === O_CHAIN) {
      const p = k.split('+');
      return { read: p[0], bootm: p[1] };
    }
  }
  return { read: 'web', bootm: 'ochain' };
}
/* 分区布局模拟: 'auto' 按 ?model 决定, 'std'/'telecom' 手动覆盖(仅内存)。 */
let PT_MANUAL = 'auto';
/* 内置 DHCP 服务开关模拟(仅内存预览)。 */
let DHCP_ENABLED = true;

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
  ubi_start: 504,
  ubi_blocks: 1544,
  ubi_mb: 193,
  k1_fit: 1,
  kernel_read: 'rawfit',
  kern_rec_start: 24117248,   // 0x1700000
  kern_rec_len: 41943040,     // 40 MiB
};

const state = {
  ok: true,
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
  ubi_start_blk: 504,
  ubi_blocks: 1544,
  kern_start_blk: 184,
  kern_blocks: 320,
  mac_valid: true,
  mac: '00:29:47:00:00:32',
  sn: 'HX5FM1PRO0123456789',
  ochain: true,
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

/* ---------- 固件包内容解析（与 bootweb/ubi_flash.c 的 DTB 规则一致，仅供预览） ----------
 * 上传 /api/upload_fw 时解析 sysupgrade.tar：扫描成员魔数(FIT/UBI#/hsqs) ->
 * 从 FIT 内核里提取内嵌 DTB -> 按 fixed-partitions 的 label/compatible/read-only
 * 判定 kernel 槽与 UBI 目标（rootfs 自声明 linux,ubi 时独立的 rootfs_data 不并入）。 */
const NAND_BLK = 131072;
const UBI_LEB = NAND_BLK - 2 * 2048;
function be32(b, o) { return (((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0); }
function cstr(b) { const e = b.indexOf(0); return (e < 0 ? b : b.subarray(0, e)).toString('latin1'); }
function fdtParse(buf, base) {
  if (base < 0 || base + 40 > buf.length || be32(buf, base) !== 0xd00dfeed) return null;
  const tot = be32(buf, base + 4), so = be32(buf, base + 8), sto = be32(buf, base + 12);
  const ssz = be32(buf, base + 32), stsz = be32(buf, base + 36);
  if (tot < 40 || base + tot > buf.length || so > tot || sto > tot ||
      stsz > tot - so || ssz > tot - sto) return null;
  const sBase = base + so, sEnd = sBase + stsz, strEnd = base + tot;
  let p = sBase, stack = [], root = null;
  while (p + 4 <= sEnd) {
    const tok = be32(buf, p); p += 4;
    if (tok === 1) {
      let e = p; while (e < sEnd && buf[e] !== 0) e++;
      if (e >= sEnd) return null;
      const n = { name: buf.subarray(p, e).toString('latin1'), props: {}, kids: [] };
      let rel = (e + 1) - sBase; p = sBase + ((rel + 3) & ~3);
      if (stack.length) stack[stack.length - 1].kids.push(n); else root = n;
      stack.push(n);
    } else if (tok === 2) {
      if (!stack.length) return null;
      stack.pop();
    } else if (tok === 3) {
      if (p + 8 > sEnd) return null;
      const plen = be32(buf, p), noff = be32(buf, p + 4); p += 8;
      if (p + plen > sEnd || noff >= ssz) return null;
      let ne = base + sto + noff, se = ne;
      while (se < strEnd && buf[se] !== 0) se++;
      const pname = buf.subarray(ne, se).toString('latin1');
      if (stack.length) stack[stack.length - 1].props[pname] = buf.subarray(p, p + plen);
      let rel = (p + plen) - sBase; p = sBase + ((rel + 3) & ~3);
    } else if (tok === 4) {
      /* NOP */
    } else if (tok === 9) {
      break;
    } else {
      return null;
    }
  }
  return root;
}
function fixedPartitionsFrom(kern, base) {
  const root = fdtParse(kern, base);
  if (!root) return null;
  let found = null;
  (function walk(n) {
    if (found) return;
    if (n.name === 'partitions' && n.kids.some(function (k) { return k.props.reg && k.props.label; })) found = n;
    for (const k of n.kids) walk(k);
  })(root);
  if (!found) return null;
  return found.kids.map(function (k) {
    const reg = k.props.reg || Buffer.alloc(0);
    let off = 0, sz = 0;
    if (reg.length === 4) sz = be32(reg, 0);
    else if (reg.length === 8) { off = be32(reg, 0); sz = be32(reg, 4); }
    else if (reg.length === 16) { off = be32(reg, 4); sz = be32(reg, 12); }
    return {
      label: k.props.label ? cstr(k.props.label) : '',
      compat: k.props.compatible ? cstr(k.props.compatible) : '',
      off: off, sz: sz, ro: Object.prototype.hasOwnProperty.call(k.props, 'read-only'),
    };
  });
}
function dtbLayoutOfKernel(kern) {
  if (!kern || kern.length < 64 || be32(kern, 0) !== 0xd00dfeed) return { err: '内核不是 FIT 镜像' };
  const magic = Buffer.from([0xd0, 0x0d, 0xfe, 0xed]);
  let parts = null, pos = 0;
  while (pos < kern.length) {
    const i = kern.indexOf(magic, pos);
    if (i < 0) break;
    const p = fixedPartitionsFrom(kern, i);
    if (p && p.length) { parts = p; break; }
    pos = i + 4;
  }
  if (!parts) return { err: '固件内核 FIT 中未找到 DTB，无法识别分区布局，拒绝写入' };
  let pk = null, pk1 = null, pk0 = null, p_rfs = null, p_rdt = null, p_ubi = null, p_k2 = null, p_k20 = null;
  parts.forEach(function (pt) {
    if (!pt.label) return;
    if (pt.label === 'kernel' && !pk) pk = pt;
    else if (pt.label === 'kernel1' && !pk1) pk1 = pt;
    else if (pt.label === 'oem_kernel1' && !pk0) pk0 = pt;
    else if (pt.label === 'rootfs' && !p_rfs) p_rfs = pt;
    else if (pt.label === 'rootfs_data' && !p_rdt) p_rdt = pt;
    else if (pt.label === 'ubi' && !p_ubi) p_ubi = pt;
    else if (pt.label === 'kernel2' && !p_k2) p_k2 = pt;
    else if (pt.label === 'oem_kernel2' && !p_k20) p_k20 = pt;
  });
  const dl = { has_kern: 0, kern_ro: 0, kern_off: 0, kern_sz: 0, kern_label: '',
    has_rootfs: 0, has_rdata: 0, has_split: 0, rootfs_off: 0, rootfs_sz: 0,
    rdata_off: 0, rdata_sz: 0, ubi_off: 0, ubi_sz: 0, ubi_label: '', ubi_linux: 0,
    kern_in_ubi: 0, bad_contig: 0, ded_rdata: 0 };
  const kc = (pk && !pk.ro) ? pk : (pk1 && !pk1.ro) ? pk1 : (pk0 && !pk0.ro) ? pk0 : (pk || pk1 || pk0);
  if (kc) {
    dl.kern_off = kc.off; dl.kern_sz = kc.sz; dl.kern_label = kc.label;
    if (kc.ro) dl.kern_ro = 1; else dl.has_kern = 1;
  }
  if (p_rfs && p_rdt && p_rfs.compat !== 'linux,ubi') {
    /* ZTE 老布局: rootfs 与 rootfs_data 连续两段合并为统一 UBI 写区 */
    dl.has_rootfs = 1; dl.has_rdata = 1; dl.has_split = 1;
    dl.rootfs_off = p_rfs.off; dl.rootfs_sz = p_rfs.sz;
    dl.rdata_off = p_rdt.off; dl.rdata_sz = p_rdt.sz;
    if (dl.rootfs_off + dl.rootfs_sz !== dl.rdata_off) dl.bad_contig = 1;
    dl.ubi_off = dl.rootfs_off; dl.ubi_sz = dl.rootfs_sz + dl.rdata_sz;
    dl.ubi_label = 'rootfs+rootfs_data';
  } else if (p_rfs) {
    /* rootfs 自身声明 linux,ubi: 只写 rootfs, 独立的 rootfs_data 分区不并入 */
    dl.has_rootfs = 1; dl.ubi_off = p_rfs.off; dl.ubi_sz = p_rfs.sz; dl.ubi_label = p_rfs.label;
    if (p_rfs.compat === 'linux,ubi') {
      dl.ubi_linux = 1;
      if (p_rdt) {
        dl.ded_rdata = 1; dl.rdata_off = p_rdt.off; dl.rdata_sz = p_rdt.sz;
      }
    }
  } else if (p_ubi) {
    dl.ubi_off = p_ubi.off; dl.ubi_sz = p_ubi.sz; dl.ubi_label = p_ubi.label;
    if (p_ubi.compat === 'linux,ubi') dl.ubi_linux = 1;
  } else if (p_k2 || p_k20) {
    const k2 = p_k2 || p_k20;
    dl.ubi_off = k2.off; dl.ubi_sz = k2.sz; dl.ubi_label = k2.label;
    if (k2.compat === 'linux,ubi') dl.ubi_linux = 1;
  }
  if (!dl.ubi_sz || (!dl.has_kern && !dl.kern_ro))
    return { err: '固件 DTB 中未找到可识别的 fixed-partitions 分区表（需 kernel 槽与 rootfs/rootfs_data/ubi 目标），拒绝写入' };
  if (!dl.has_kern && !dl.ubi_linux)
    return { err: '固件 DTB 的 kernel 槽只读但 UBI 目标未声明 compatible="linux,ubi"，拒绝写入' };
  dl.kern_in_ubi = (!dl.has_kern && dl.kern_ro) ? 1 : 0;
  const FLOOR = 0x300000, FLASH = 256 * 1048576;
  if (dl.bad_contig) return { err: '固件 DTB 的 rootfs 与 rootfs_data 不连续，无法合并为统一 UBI 写区' };
  if ((dl.kern_off % NAND_BLK) || (dl.kern_sz % NAND_BLK) || (dl.ubi_off % NAND_BLK) ||
      (dl.ubi_sz % NAND_BLK) || !dl.kern_sz || !dl.ubi_sz)
    return { err: '固件 DTB 分区未按 128KiB 块对齐或大小为零' };
  if (dl.kern_off < FLOOR || dl.ubi_off < FLOOR)
    return { err: '固件 DTB 写入分区进入 U-Boot 保留区，拒绝写入' };
  if (dl.kern_off + dl.kern_sz > dl.ubi_off)
    return { err: '固件 DTB 的 kernel 与 UBI 重叠或越序，拒绝写入' };
  if (dl.ubi_off + dl.ubi_sz > FLASH || dl.kern_off + dl.kern_sz > FLASH)
    return { err: '固件 DTB 的写入区超出 flash 末尾，拒绝写入' };
  if (Math.floor(dl.ubi_sz / NAND_BLK) > 2016)
    return { err: '固件 DTB 的 UBI 写区超出引擎上限' };
  if (dl.ded_rdata) {
    if ((dl.rdata_off % NAND_BLK) || (dl.rdata_sz % NAND_BLK) || dl.rdata_sz < 2 * NAND_BLK ||
        dl.rdata_off < FLOOR || dl.rdata_off + dl.rdata_sz > FLASH ||
        Math.floor(dl.rdata_sz / NAND_BLK) > 2016)
      return { err: '固件 DTB 的独立 rootfs_data 分区无效（未对齐/越界/与写入区重叠），拒绝写入' };
  }
  function ov(aO, aS, bO, bS) { return aO < bO + bS && bO < aO + aS; }
  for (const pt of parts) {
    if (!pt.label || !pt.sz) continue;
    const isKern = dl.has_kern && pt.label === dl.kern_label;
    const isUbi = dl.has_split ? (pt.label === 'rootfs' || pt.label === 'rootfs_data')
                               : (!!dl.ubi_label && pt.label === dl.ubi_label);
    if (dl.has_kern && !isKern && ov(dl.kern_off, dl.kern_sz, pt.off, pt.sz))
      return { err: '固件 DTB 的 kernel 区与分区 ' + pt.label + ' 重叠，拒绝写入' };
    if (!isUbi && ov(dl.ubi_off, dl.ubi_sz, pt.off, pt.sz))
      return { err: '固件 DTB 的 UBI 区与分区 ' + pt.label + ' 重叠（只写 kernel 槽与 UBI 目标分区），拒绝写入' };
    if (dl.ded_rdata && pt.label !== 'rootfs_data' &&
        ov(dl.rdata_off, dl.rdata_sz, pt.off, pt.sz))
      return { err: '固件 DTB 的独立 rootfs_data 分区与分区 ' + pt.label + ' 重叠，拒绝写入' };
  }
  if (dl.ded_rdata && dl.has_kern && ov(dl.kern_off, dl.kern_sz, dl.rdata_off, dl.rdata_sz))
    return { err: '固件 DTB 的独立 rootfs_data 分区与 kernel 区重叠，拒绝写入' };
  if (dl.ded_rdata && ov(dl.ubi_off, dl.ubi_sz, dl.rdata_off, dl.rdata_sz))
    return { err: '固件 DTB 的独立 rootfs_data 分区与 UBI 写区重叠，拒绝写入' };
  return { dl: dl };
}
function buildProbe(kern, root) {
  const r = dtbLayoutOfKernel(kern);
  if (r.err) return { ok: false, msg: r.err };
  const dl = r.dl, hasKernPart = dl.has_kern ? 1 : 0, kiu = dl.kern_in_ubi;
  let ubiMb, ubiOk = false, whyU = '', rres = 0, rootfsLebs = 0;
  if (root.type === 'ubi') {
    if (root.data.length > dl.ubi_sz) return { ok: false, msg: '固件包 UBI 镜像超出统一区上限' };
    ubiMb = Math.floor(root.data.length / 1048576);
  } else {
    rootfsLebs = Math.ceil(root.data.length / UBI_LEB);
    if (kiu) {
      const kpebs = Math.ceil(kern.length / UBI_LEB);
      ubiMb = Math.floor((2 + kpebs + rootfsLebs) * NAND_BLK / 1048576);
    } else {
      ubiMb = Math.floor(root.data.length / 1048576);
      if (hasKernPart && rootfsLebs > 0 && !dl.ded_rdata) {
        if (process.env.MOCK_UBI_OK !== '0') {
          ubiOk = true; rres = Math.min(rootfsLebs, Math.floor(dl.ubi_sz / NAND_BLK));
        } else whyU = 'NAND 现有 UBI 与固件 DTS 不符（模拟）';
      }
    }
  }
  const b = Math.floor;
  const split = dl.has_split, ded = dl.ded_rdata;
  const hasRdata = split || ded;
  const rdu = ded ? (process.env.MOCK_RDATA_UBI_OK === '0' ? 0 : 1) : 0;
  if (ded) { ubiOk = !!rdu; whyU = rdu ? '' : 'rootfs_data 分区无有效 UBI 卷'; }
  return {
    ok: true, kind: kiu ? 'ubi' : 'combo', kernel_part: hasKernPart, dts: 0,
    kern_start: b(dl.kern_off / NAND_BLK), kern_blocks: b(dl.kern_sz / NAND_BLK),
    ubi_start: b(dl.ubi_off / NAND_BLK), ubi_blocks: b(dl.ubi_sz / NAND_BLK),
    rootfs_start: split ? b(dl.rootfs_off / NAND_BLK) : b(dl.ubi_off / NAND_BLK),
    rootfs_blocks: split ? b(dl.rootfs_sz / NAND_BLK) : b(dl.ubi_sz / NAND_BLK),
    rdata_start: hasRdata ? b(dl.rdata_off / NAND_BLK) : 0,
    rdata_blocks: hasRdata ? b(dl.rdata_sz / NAND_BLK) : 0,
    kern_mb: b(kern.length / 1048576), ubi_mb: ubiMb,
    kern_part_mb: b(dl.kern_sz / 1048576), ubi_part_mb: b(dl.ubi_sz / 1048576),
    rootfs_part_mb: b((split ? dl.rootfs_sz : dl.ubi_sz) / 1048576),
    rdata_part_mb: hasRdata ? b(dl.rdata_sz / 1048576) : 0,
    kern_label: dl.kern_label || 'kernel', ubi_label: dl.ubi_label || 'UBI',
    read_default: hasKernPart ? 'post' : 'web', read_locked: hasKernPart ? 0 : 1,
    pre_ok: hasKernPart, post_ok: hasKernPart, bootm_default: 'ochain',
    kern_in_ubi: kiu,
    rdata_dedicated: ded,
    rdata_ubi_ok: rdu,
    ubi_ok: ded ? !!rdu : !!(ubiOk && rootfsLebs), ubi_msg: whyU,
    kern_res: 0, rootfs_res: (ubiOk && rootfsLebs) ? rres : 0,
    msg: '已上传并识别（模拟解析包内容）',
  };
}
function probeFirmware(buf) {
  if (buf.length >= 512 && be32(buf, 0) === 0x55424923)
    return { ok: false, msg: '纯 UBI 镜像不含内核 FIT/DTB，无法识别分区布局，拒绝写入（请上传含 FIT 内核的 sysupgrade.tar 或 kernel+UBI 组合包）' };
  if (buf.length >= 1024 && buf.subarray(257, 262).toString('latin1') === 'ustar') {
    let kern = null, rootUbi = null, rootSquash = null, off = 0;
    while (off + 512 <= buf.length) {
      const h = buf.subarray(off, off + 512);
      let zero = true;
      for (let i = 0; i < 512; i++) { if (h[i] !== 0) { zero = false; break; } }
      if (zero) break;
      const name = cstr(h.subarray(0, 100));
      const tflag = h[156] || 48;
      const size = parseInt(cstr(h.subarray(124, 136)).trim() || '0', 8) || 0;
      const dOff = off + 512;
      if (dOff + size <= buf.length && (tflag === 48 || tflag === 0)) {
        const base = name.split('/').pop();
        const head = buf.subarray(dOff, dOff + Math.min(size, 8));
        if (base === 'kernel' && size >= 64 && be32(head, 0) === 0xd00dfeed)
          kern = buf.subarray(dOff, dOff + size);
        else if (base === 'root' && size >= 4) {
          if (head.subarray(0, 4).toString('latin1') === 'UBI#') rootUbi = buf.subarray(dOff, dOff + size);
          else if (be32(head, 0) === 0x68737173) rootSquash = buf.subarray(dOff, dOff + size);
        }
      }
      off = dOff + Math.ceil(size / 512) * 512;
    }
    if (kern && rootUbi) return buildProbe(kern, { type: 'ubi', data: rootUbi });
    if (kern && rootSquash) return buildProbe(kern, { type: 'squash', data: rootSquash });
    if (!kern && rootUbi)
      return { ok: false, msg: '固件包只有 UBI 镜像、没有 FIT 内核与 DTB，无法识别分区布局，拒绝写入' };
    if (rootSquash && !kern)
      return { ok: false, msg: '固件包只有 SquashFS rootfs、没有内核，无法刷写（需要 FIT 内核 + rootfs）' };
    return { ok: false, msg: 'sysupgrade 包内未识别出可用内容：需要 FIT 内核 + SquashFS rootfs，或 FIT 内核 + UBI 镜像' };
  }
  return { ok: false, msg: '模拟后台仅解析 sysupgrade.tar（FIT 内核 + SquashFS/UBI）；真机支持更多格式' };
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
  if (m === 'GET' && p === '/api/dhcp') return json(res, { ok: true, dhcp: DHCP_ENABLED });
  if (m === 'GET' && p === '/api/layout') return json(res, Object.assign({}, layout, oMode()));
  if (m === 'GET' && p === '/api/state') {
    const mode = oMode();
    return json(res, Object.assign({}, state, mode, {
      ochain: mode.read !== 'web',
      o: O_CHAIN,
      o_has_bootm: O_CHAIN.indexOf('bootm 0x88000000') >= 0,
    }));
  }
  if (m === 'GET' && p === '/api/o') {
    const mode = oMode();
    return json(res, { ok: true, env_crc_ok: true, o: O_CHAIN, read: mode.read, bootm: mode.bootm });
  }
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
    /* 上传固件检测模拟：不解析 multipart，按 combo 包（独立 kernel 分区 +
     * 合成 UBI 两卷）返回与真实 /api/upload_fw 相同的字段。 */
    if (p === '/api/upload_fw') {
      const chunks = [];
      req.on('data', function (c) { chunks.push(c); });
      req.on('end', function () {
        const body = Buffer.concat(chunks);
        /* 按真实包内容解析（tar -> FIT -> DTB fixed-partitions），与后端规则一致 */
        return json(res, probeFirmware(body));
      });
      return;
    }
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
    if (p === '/api/dhcp') {
      const v = u.searchParams && u.searchParams.get('set');
      if (v === '0') DHCP_ENABLED = false;
      else if (v === '1') DHCP_ENABLED = true;
      return json(res, { ok: true, dhcp: DHCP_ENABLED,
        msg: '[模拟] DHCP 已' + (DHCP_ENABLED ? '开启' : '关闭') + '（仅内存预览）' });
    }
    if (p === '/api/reboot')
      return json(res, { ok: true, msg: '[模拟] 设备正在重启' });
    if (p === '/api/boot_installed')
      return json(res, { ok: true, msg: '[模拟] 正在退出恢复台并启动系统（不重启）' });
    if (p === '/api/boot_mode') {
      const q = u.searchParams;
      const read = q.get('read');
      if (read !== 'web' && read !== 'pre' && read !== 'post')
        return json(res, { ok: false, msg: 'read must be web|pre|post' });
      let bootm = q.get('bootm') === 'bootweb' ? 'bootweb' : 'ochain';
      if (read === 'post') bootm = 'ochain';
      O_CHAIN = O_TPL[read + '+' + bootm];
      const mode = oMode();
      return json(res, { ok: true, read: mode.read, bootm: mode.bootm,
        msg: '[模拟] 引导方式已切换为 read=' + mode.read + ' + bootm=' + mode.bootm + '（仅改 env o，下次开机生效）' });
    }
    if (p === '/api/flash_commit')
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
  'var vpDemoKiU=location.search.indexOf("demo=kiu")>=0;',
  'setTimeout(function(){try{if(vpParts&&$("vParts"))switchView("vParts");',
  'logLine("[模拟后台] 已连接：这是静态预览，所有写入按钮只演示 UI，不会真正擦写设备。");',
  '}catch(e){}},150);',
  'setTimeout(function(){try{if(vpDemoKiU&&typeof applyProbe==="function"){switchView("vSys");applyProbe({ok:true,kind:"ubi",kernel_part:0,dts:0,kern_in_ubi:1,kern_start:184,kern_blocks:320,ubi_start:504,ubi_blocks:1544,rootfs_start:504,rootfs_blocks:1544,rdata_start:0,rdata_blocks:0,kern_mb:7,ubi_mb:31,kern_part_mb:40,ubi_part_mb:193,rootfs_part_mb:193,rdata_part_mb:0,kern_label:"kernel1",ubi_label:"kernel2",read_default:"web",read_locked:1,pre_ok:0,post_ok:0,bootm_default:"ochain",ubi_ok:false,ubi_msg:"",kern_res:0,rootfs_res:0,msg:"已上传并识别（模拟）"});}}catch(e){}},700);',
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
