var ST={model:'',version:'',ubi_ready:false,fw_ok:false,oem_k1_ok:false,parts:[]};
/* API 的 parts[].idx 从 0 开始（u-boot=0）；原厂 /proc/mtd 从 mtd1 起是 u-boot，显示时 +1 */
var MTD_OFFSET=1;
var VIEW_MAP={vSys:'viewSys',vParts:'restoreSel',vTools:'viewTools'};
/* 严格对应原厂 /proc/mtd 的 mtd1–mtd11（mtd0 是整片 NAND 虚拟视图，不作为分区列出）。
   rootfs1/rootfs2 是内核启动后从 UBI 卷虚拟出来的块设备，没有独立 Flash 区域，不列出、不备份。 */
var OEM_PT=[
  [1,'u-boot','0x00000000','3M','引导；env 在尾部 0x280000–0x300000 (512K)，只读'],
  [2,'others','0x00300000','2M','严格只读，仅备份'],
  [3,'parameter tags','0x00500000','2M','设备参数，严格只读，仅备份'],
  [4,'wlan','0x00700000','2M','Wi-Fi 校准，严格只读，仅备份'],
  [5,'usercfg','0x00900000','8M','原厂配置，严格只读，仅备份'],
  [6,'middle','0x01100000','6M','BootWeb 镜像与 zxbw_state 状态区'],
  [7,'kernel1','0x01700000','40M','原厂主系统，严格只读，不触碰'],
  [8,'kernel2','0x03f00000','40M','重建 UBI 覆盖区，可还原'],
  [9,'osgi1','0x06700000','50M','重建 UBI 覆盖区，可还原'],
  [10,'osgi2','0x09900000','50M','重建 UBI 覆盖区，可还原'],
  [11,'plugin_data','0x0cb00000','53M','重建 UBI 覆盖区，可还原']
];
function mtdNo(i){return i+MTD_OFFSET;}
function notice(msg){var e=$('notice');if(!e)return;e.hidden=!msg;e.textContent=msg||'';}
function switchView(key){
  var target=VIEW_MAP[key];if(!target)return;
  for(var k in VIEW_MAP){setHidden(VIEW_MAP[k],VIEW_MAP[k]!==target);var b=$(k);if(b)b.className=(k===key?'on':'');}
  setHidden('pnav',key!=='vParts');
}
/* 侧边栏「分区列表」：mtd号 + 名称 + 大小，起始/说明放 title，点击跳到对应卡片（同 350 的 pnav）。 */
function renderPartNav(){
  var nav=$('pnav');if(!nav)return;nav.innerHTML='';
  OEM_PT.forEach(function(r){
    var a=document.createElement('a');a.href='#pc-mtd'+r[0];
    a.title='起始 '+r[2]+' · 大小 '+r[3]+' · '+r[4];
    a.innerHTML='<b>mtd'+r[0]+'</b><span>'+r[1]+'</span><i>'+r[3]+'</i>';
    nav.appendChild(a);
  });
}
function renderInfo(){
  var dev=$('device');if(dev){
    var lines=['型号: '+ST.model,'版本: '+(ST.version||'v2.0'),'UBI: '+(ST.ubi_ready?'已就绪':'待重建'),'固件: '+(ST.fw_ok?'正常':(ST.oem_k1_ok?'未刷入':'待刷入'))];
    dev.textContent=lines.join('\n');
  }
  renderPartNav();
  var brief=$('devBrief');if(brief)brief.textContent=ST.model+' · '+(ST.version||'v2.0');
  var here=$('here');if(here)here.textContent=location.href;
  var addr=$('addr');if(addr)addr.textContent='http://192.168.1.1/';
  var pcip=$('pcip');if(pcip)pcip.textContent='192.168.1.100';
  var fw=$('sysFullNote');if(fw)fw.textContent=ST.ubi_ready?'UBI 已就绪，上传固件后可选利用之前 UBI 卷就地更新。':'首次刷机：直接上传固件，检测通过后确认写入（自动建区）。';
}
function parseSz(s){var m=/^(\d+(?:\.\d+)?)\s*([MK])$/i.exec(s||'');if(!m)return 0;return Math.round(parseFloat(m[1])*(m[2].toUpperCase()==='M'?1048576:1024));}
/* 本次页面会话内已解锁的分区 idx（mtd2~7 用于恢复原厂，需手动确认解锁） */
var UNLOCKED={};
/* HX5 ZX279132 是 SPI-NAND：页 2 KiB、spare 128 B。
   注意 hw.h 里的 NAND_OOB_SIZE(64) 只用于坏块标记读取宽度，非真实 spare。
   oob 镜像每页 stride = 2048+128 = 2176（兼容 64 B 导出的 2112）。 */
var NAND_PAGE=2048,NAND_OOB=128;
var MODE_TOUCHED={};
/* 按文件大小判别镜像格式。oob 尺寸(每页 page+spare)严格大于分区，
   与 padnand(等大)、skipnand(紧凑,偏小)区间不重叠，可精确识别。 */
function oobSize(partSz,oob){
  var pages=partSz/NAND_PAGE;
  return pages*(NAND_PAGE+oob);
}
function autoMode(size,partSz){
  if(!size)return '';
  if(size===oobSize(partSz,128)||size===oobSize(partSz,64))return 'oob';
  if(size===partSz)return 'padnand';
  if(size<partSz)return 'skipnand';
  return '';
}
/* 校验所选模式与文件是否匹配，更新卡片提示，返回是否可刷写。 */
function modeCheck(i){
  var f=$('rf'+i),sel=$('md'+i),note=$('mn'+i);
  var partSz=(ST.parts&&ST.parts[i])?ST.parts[i].size:parseSz(OEM_PT[i][3]);
  if(!f||!f.files[0]){if(note){note.textContent='';note.className='hint';}return false;}
  var size=f.files[0].size,auto=autoMode(size,partSz);
  var mode,ok=false,msg='';
  /* 模式取值只有两条路径，避免 select 旧值与自动判别打架：
     已手动锁定(MODE_TOUCHED)→ 完全按 select 的强制值；
     未锁定 → 完全按本次文件 auto，并把 select 同步成 auto（含清空），
     这样换文件后不会残留上一次的强制模式去误判新文件。 */
  /* 只有"锁定且值非空"才算强制；选回"自动判别"(空值)等同未锁定，回到 auto。 */
  if(MODE_TOUCHED[i]&&sel&&sel.value){
    mode=sel.value;
  }else{
    MODE_TOUCHED[i]=false;
    mode=auto;
    if(sel&&sel.value!==mode)sel.value=mode;
  }
  if(mode==='padnand'){
    ok=(size===partSz);
    msg=ok?('padnand：镜像与分区等大 '+fmtSz(size)+'，按好块顺序原位写入（坏块位填 FF）')
          :('padnand 要求文件与分区等大（'+fmtSz(partSz)+'），当前 '+fmtSz(size));
  }else if(mode==='skipnand'){
    ok=(size>0&&size<=partSz);
    msg=ok?('skipnand：紧凑镜像 '+fmtSz(size)+'，跳过坏块顺序写入，好块用尽即停'
             +(size===partSz?'（等大文件尾部空数据不写入）':''))
          :('skipnand 文件不能大于分区（'+fmtSz(partSz)+'）');
  }else if(mode==='oob'){
    ok=(size===oobSize(partSz,128)||size===oobSize(partSz,64));
    msg=ok?('oob：带 spare 备份 '+fmtSz(size)+'（每页 2048+128），按原厂块位写回主区、spare 不改写')
          :('oob 要求文件 = 页数×(2048+128) '+fmtSz(oobSize(partSz,128))+'（或 2048+64 '+fmtSz(oobSize(partSz,64))+'），当前 '+fmtSz(size));
  }else{
    ok=false;msg='无法判别镜像格式：文件 '+fmtSz(size)+'、分区 '+fmtSz(partSz)+'（padnand 需等大，skipnand 需更小）';
  }
  if(note){note.textContent=f.files[0].name+' · '+msg;note.className='hint '+(ok?'good':'bad');}
  if(sel&&!MODE_TOUCHED[i]&&auto)sel.value=auto;
  return ok;
}
function renderCards(){
  var box=$('cards');if(!box)return;box.innerHTML='';
  /* 静态预览（无 /api/info）时用原厂分区表兜底，保证上传框与刷写按钮可见 */
  var parts=(ST.parts&&ST.parts.length)?ST.parts:OEM_PT.map(function(r){return {name:r[1],size:parseSz(r[3])};});
  parts.forEach(function(p,i){
    var n=i+1;
    var bootOnly=(i===0);                 /* mtd1 u-boot：含 BTL/代码，始终只读 */
    var needUnlock=(i>=1&&i<=6);          /* mtd2~7：原厂分区，解锁后可写回恢复原厂 */
    var directWrite=(i>=7);               /* mtd8~11：重建 UBI 覆盖区，直接可写 */
    var unlocked=!!UNLOCKED[i];
    var canWrite=directWrite||(needUnlock&&unlocked);
    var card=document.createElement('div');card.className='pc';card.id='pc-mtd'+n;
    var html='<div class="ph"><b>mtd'+n+' '+p.name+'</b><span class="sz">'+fmtSz(p.size)+'</span></div><div class="pd">';
    if(bootOnly)html+='含 BTL 与 U-Boot 代码，始终只读，仅可备份。';
    else if(needUnlock&&!unlocked)html+='原厂分区，默认锁定；点「解锁刷写」后可上传原厂备份还原。';
    else html+='可上传镜像写回 Flash（选好文件后「刷写」按钮启用）。';
    html+='</div><div class="row">';
    if(canWrite)html+='<input type="file" id="rf'+i+'" accept=".bin,.img" aria-label="mtd'+n+' 还原镜像">'
      +'<select id="md'+i+'" aria-label="mtd'+n+' 镜像模式" title="选文件后自动判别，也可强制切换：padnand 等大补 FF / skipnand 紧凑跳坏块 / oob 带 spare(2048+128)">'
      +'<option value="">自动判别（选文件后识别）</option>'
      +'<option value="padnand">padnand · 等大补 FF</option>'
      +'<option value="skipnand">skipnand · 紧凑跳坏块</option>'
      +'<option value="oob">oob · 带 spare(2048+128)</option>'
      +'</select>'
      +'<button class="hx-restore-btn" id="rb'+i+'" disabled>刷写</button>';
    else if(needUnlock)html+='<button class="hx-unlock-btn" id="ub'+i+'">🔒 解锁刷写</button>';
    html+='<a class="btn btn-sec btn-right" href="/api/backup?mtd='+i+'">下载备份</a>';
    if(canWrite)html+='<div class="hint" id="mn'+i+'" style="margin-top:7px"></div>';
    html+='</div><div class="prow" id="rr'+i+'" hidden><progress class="pbar" id="rbar'+i+'" max="100" value="0"></progress><span class="hint" id="rst'+i+'"></span></div></div>';
    card.innerHTML=html;box.appendChild(card);
    if(needUnlock&&!unlocked){var ub=$('ub'+i);if(ub)ub.onclick=function(){unlockPart(i);};}
    if(canWrite){
      var f=$('rf'+i),sel=$('md'+i),b=$('rb'+i);
      f.onchange=function(){MODE_TOUCHED[i]=false;b.disabled=!modeCheck(i);}; /* 换文件后重新自动判别 */
      sel.onchange=function(){MODE_TOUCHED[i]=true;b.disabled=!modeCheck(i);}; /* 手动强制切换后锁定 */
      b.onclick=function(){restorePart(i);};
    }
  });
}
function unlockPart(i){
  var n=i+1;
  if(!confirm('危险操作：mtd'+n+' 是原厂分区。\n\n解锁后可用备份写回，用于恢复原厂；写错内容可能导致无法开机，只能靠串口救砖。解锁仅本次页面会话有效。\n\n确认解锁 mtd'+n+'？'))return;
  UNLOCKED[i]=1;renderCards();logLine('已解锁 mtd'+n+'（本次页面会话有效）');
}
function restorePart(i){
  var f=$('rf'+i);if(!f||!f.files[0])return;
  if(!modeCheck(i)){notice('镜像格式与所选模式不匹配，未写入');return;}
  var n=mtdNo(i),hdr=$('rf'+i).closest('.pc').querySelector('.ph b');
  var name=hdr?hdr.textContent.replace(/^mtd\d+\s*/,''):('mtd'+n);
  /* modeCheck 已通过并同步好 select：自动模式=auto 值，强制模式=用户选择值。
     这里只信 select，不再另算 autoMode，避免两条取值路径不一致。 */
  var sel=$('md'+i),mode=(sel&&sel.value)?sel.value:'';
  var modeTxt=mode==='padnand'?'padnand（等大补 FF）':(mode==='skipnand'?'skipnand（紧凑跳坏块）':(mode==='oob'?'oob（带 spare 2048+128，只写主区）':mode));
  if(!confirm('确认把 '+f.files[0].name+' 还原到 mtd'+n+' '+name+'？\n镜像模式：'+modeTxt+'（按好块顺序写入并逐页回读校验）\n该操作会擦写 Flash，过程中请勿断电。'))return;
  busy(true);setHidden('rr'+i,false);$('rst'+i).textContent='正在上传并还原 mtd'+n+' '+name+'...';
  var url='/api/restore_mtd?mtd='+i+(mode?'&mode='+mode:'');
  postFile(url,f,function(r){setProgress($('rbar'+i),r);}).then(function(j){
    busy(false);$('rst'+i).textContent=j.ok?(j.msg||'还原完成'):('失败: '+j.msg);notice(j.ok?'':'还原失败: '+j.msg);
  }).catch(function(j){busy(false);$('rst'+i).textContent='失败: '+(j.msg||'传输中断');notice('还原失败');});
}
/* 块号(128KiB) -> 覆盖的原厂 mtd 分区映射。基于 OEM_PT 预计算块区间，
 * UBI 区写入会整区重建，覆盖其中的 mtd8–11 全部原厂分区，必须如实标出。 */
var PT_BLKS=OEM_PT.map(function(r){
  var off=parseInt(r[2],16),sz=parseInt(r[3])*1048576;
  return [r[0],r[1],off/131072,(off+sz)/131072];
});
function mtdSpan(s,n){
  var out=[],e=s+n;
  PT_BLKS.forEach(function(p){
    var lo=Math.max(s,p[2]),hi=Math.min(e,p[3]);
    if(hi>lo)out.push('mtd'+p[0]+'('+p[1]+')'+((hi-lo)<(p[3]-p[2])?'部分':''));
  });
  return out.length?out.join(' + '):'?';
}
/* 紧凑形式：连续整区合并为 mtd8–11，部分覆盖标"部分" */
function mtdSpanC(s,n){
  var e=s+n,hits=[];
  PT_BLKS.forEach(function(p){
    var lo=Math.max(s,p[2]),hi=Math.min(e,p[3]);
    if(hi>lo)hits.push({no:p[0],full:(hi-lo)>=(p[3]-p[2])});
  });
  var out=[],i=0;
  while(i<hits.length){
    var j=i;
    while(j+1<hits.length&&hits[j+1].no===hits[j].no+1&&hits[j].full&&hits[j+1].full)j++;
    if(hits[i].full&&j>i)out.push('mtd'+hits[i].no+'–'+hits[j].no);
    else for(var k=i;k<=j;k++)out.push('mtd'+hits[k].no+(hits[k].full?'':'部分'));
    i=j+1;
  }
  return out.join('+')||'?';
}
function loadLayout(){
  var st=$('sysLayoutSt'),bsel=$('sysBootSel'),bst=$('sysBootSt');
  getJSON('/api/layout').then(function(j){
    if(!j||!j.ok)return;
    if(st)st.textContent='内核槽 '+mtdSpanC(j.kern_start,j.kern_blocks)
      +' '+(j.kern_blocks*128/1024)+'M，UBI 区 '+mtdSpanC(j.ubi_start,j.ubi_blocks)
      +' '+j.ubi_mb+'M';
    if(bsel)bsel.value=j.boot==='bootcmd'?'bootcmd':'ram';
    if(bst)bst.textContent=j.boot==='bootcmd'
      ?('当前: 委托 bootcmd（bootweb 启动前整区读 0x'+(j.kern_start*131072).toString(16)+'，'+(j.kern_blocks*128/1024)+'M；kernel1 FIT 头'+(j.k1_fit?'有效':'无效!')+'）')
      :'当前: bootweb 读内存引导';
  }).catch(function(){ if(st)st.textContent=''; });
}
function applyProbe(j){
  var bsel=$('sysBootSel'),bst=$('sysBootSt'),pr=$('sysProbe'),go=$('sysCommitGo');
  var ply=$('sysProbeLayout');
  var reuseRow=$('sysReuseRow'),reuseChk=$('sysReuseChk'),reuseSt=$('sysReuseSt');
  var kindTxt=j.kind==='combo'?'kernel+UBI 组合包（内核独立分区）'
             :'UBI 型固件（内核在 UBI 卷内，无独立分区）';
  var txt='识别: '+kindTxt+'；内核 '+j.kern_mb+'M，UBI '+j.ubi_mb+'M。'
    +(j.kind==='combo'
      ?'内核 FIT 裸写内核槽，UBI 镜像写 UBI 区；保护区 mtd1–6 不动'
      :'合成 UBI 卷写入，mtd1–7 不动，内核进 UBI 卷');
  /* 写入布局单独一行、加色标明 */
  var lay=j.kind==='combo'
    ?('写入布局: 内核槽 '+mtdSpanC(j.kern_start,j.kern_blocks)
      +'（'+(j.kern_blocks*128/1024)+'M）+ UBI 区 '+mtdSpanC(j.ubi_start,j.ubi_blocks)
      +'（'+j.ubi_mb+'M，整区重建）'+(j.dts===0?'，按包内 DTB 声明':'，自动探测'))
    :('写入布局: OpenWrt UBI 区 '+mtdSpanC(j.ubi_start,j.ubi_blocks)
      +'（'+j.ubi_mb+'M，整区重建，覆盖原厂静态分区）');
  if(pr){pr.hidden=false;pr.textContent=txt;}
  if(ply){ply.hidden=false;ply.textContent=lay;}
  if(reuseRow){
    if(j.ubi_ok){
      reuseRow.hidden=false;
      if(reuseChk)reuseChk.checked=true;
      if(reuseSt)reuseSt.textContent='现有 UBI 卷表校验通过（kernel/rootfs 卷名与预留匹配）：kernel+rootfs 卷将重写，rootfs_data（配置）清空；内核预留 '+j.kern_res+' 块 / rootfs 预留 '+j.rootfs_res+' 块';
    }else{
      reuseRow.hidden=true;
      if(reuseChk)reuseChk.checked=false;
      if(reuseSt)reuseSt.textContent='';
    }
  }
  if(bsel){
    bsel.value=j.boot_default==='bootcmd'?'bootcmd':'ram';
    bsel.disabled=!!j.boot_locked;
  }
  if(bst)bst.textContent=j.boot_locked?'内核无独立分区，引导固定为 bootweb 读内存（不可选）'
    :'内核有独立分区，默认委托 bootcmd 引导（可切换）';
  if(go){go.disabled=false;}
}
function doUploadProbe(){
  var f=$('sysFullFile');
  if(!f||!f.files[0]){notice('请先选择 OpenWrt 固件');return;}
  var go=$('sysCommitGo');if(go){go.disabled=true;}
  var pr=$('sysProbe');if(pr){pr.hidden=true;}
  var ply=$('sysProbeLayout');if(ply){ply.hidden=true;}
  var reuseRow=$('sysReuseRow');if(reuseRow)reuseRow.hidden=true;
  busy(true);setHidden('sysFullRow',false);
  $('sysFullSt').textContent='正在上传固件并检测...';
  postFile('/api/upload_fw',f.files[0],function(r){setProgress($('sysFullBar'),r);}).then(function(j){
    busy(false);
    if(j.ok){
      $('sysFullSt').textContent='检测通过，请核对下方信息后点「确认写入」';
      applyProbe(j);
    }else{
      $('sysFullSt').textContent='检测失败: '+j.msg;notice('固件检测未通过: '+j.msg);
    }
  }).catch(function(j){busy(false);$('sysFullSt').textContent='失败: '+(j.msg||'传输中断');notice('上传失败');});
}
function doCommit(){
  var bsel=$('sysBootSel'),boot=bsel?bsel.value:'ram';
  var reuseChk=$('sysReuseChk'),reuseRow=$('sysReuseRow');
  var reuse=(reuseRow&&!reuseRow.hidden&&reuseChk&&reuseChk.checked)?1:0;
  var bootTxt=boot==='bootcmd'?'委托 bootcmd（bootweb 启动前整区 nand read 内核分区）':'bootweb 读内存引导';
  var reuseTxt=reuse?'写入方式: 利用之前 UBI 卷就地更新（rootfs_data 清空）':'写入方式: 全量重建 UBI 区';
  if(!confirm('确认写入固件？\n'+reuseTxt+'；引导方式: '+bootTxt+'。\n过程中请勿断电。'))return;
  busy(true);setHidden('sysFullRow',false);$('sysFullSt').textContent='正在写入 Flash，请勿断电...';
  postJSON('/api/flash_commit?boot='+boot+'&reuse='+reuse).then(function(j){
    busy(false);$('sysFullSt').textContent=j.ok?(j.msg||'刷写完成，请重启'):('失败: '+j.msg);
    notice(j.ok?'刷写完成，请点击左侧「重启」':'刷写失败');loadInfo();loadLayout();
  }).catch(function(j){busy(false);$('sysFullSt').textContent='失败: '+(j.msg||'传输中断');notice('刷写失败');});
}
function doRamBoot(){
  var f=$('sysRamBootFile');if(!f||!f.files[0]){notice('请先选择 initramfs FIT 镜像');return;}
  if(!confirm('确认引导内存镜像？\n不写 Flash、不改 bootcmd；引导成功后页面会断开，断电或重启即回到已安装系统。'))return;
  busy(true);setHidden('sysRamBootRow',false);
  $('sysRamBootSt').textContent='正在上传并校验 FIT...';
  postFile('/api/boot_ram',f.files[0],function(r){setProgress($('sysRamBootBar'),r);}).then(function(j){
    if(j.ok){
      $('sysRamBootSt').textContent=j.msg||'校验通过，正在引导...';
      notice('已提交内存引导，页面即将断开');
      /* do_bootm 成功后不会再有响应；若页面仍活着说明被 U-Boot 拒绝。 */
      setTimeout(function(){
        if(document&&document.body){notice('若页面仍可操作，说明 bootm 拒绝了镜像，请用串口查看原因');}
      },4000);
      return; /* 故意不 busy(false)：成功路径不会回到本页 */
    }
    busy(false);$('sysRamBootSt').textContent='失败: '+j.msg;notice('内存引导失败: '+j.msg);
  }).catch(function(j){
    busy(false);$('sysRamBootSt').textContent='失败: '+(j.msg||'传输中断');notice('内存引导失败');
  });
}
/* ---- bootweb 升级镜像预检: 选文件即解析 uImage 头, 不通过禁用升级按钮 ---- */
var CRC_T=(function(){var t=[],c,n,k;for(n=0;n<256;n++){c=n;for(k=0;k<8;k++)c=(c&1)?(0xEDB88320^(c>>>1)):(c>>>1);t[n]=c>>>0;}return t;})();
function crc32(buf){var c=0xFFFFFFFF,i;for(i=0;i<buf.length;i++)c=CRC_T[(c^buf[i])&0xFF]^(c>>>8);return (c^0xFFFFFFFF)>>>0;}
function u32be(b,o){return ((b[o]<<24)|(b[o+1]<<16)|(b[o+2]<<8)|b[o+3])>>>0;}
function probeBwImg(){
  var f=this.files[0],note=$('upgNote'),btn=$('upgrade');
  if(!f){if(btn)btn.disabled=true;if(note)note.textContent='';return;}
  var bad=function(m){if(note)note.textContent='镜像无效: '+m;if(btn)btn.disabled=true;};
  if(f.size<4096||f.size>262144)return bad('大小 '+f.size+' 字节，超出 4 KiB ~ 256 KiB 范围');
  var rd=new FileReader();
  rd.onload=function(){
    var b=new Uint8Array(rd.result);
    if(u32be(b,0)!==0x27051956)return bad('缺少 uImage 魔数（这不是 bootweb uImage？）');
    var hdr=new Uint8Array(b.slice(0,64));hdr[4]=0;hdr[5]=0;hdr[6]=0;hdr[7]=0;
    if(crc32(hdr)!==u32be(b,4))return bad('头 CRC 不符');
    var isz=u32be(b,12);
    if(isz<4096||isz>262144||isz+64>f.size)return bad('payload 大小异常 ('+isz+' 字节)');
    if(crc32(b.subarray(64,64+isz))!==u32be(b,24))return bad('数据 CRC 不符（文件损坏？）');
    var name='',i;for(i=32;i<64&&b[i];i++)name+=String.fromCharCode(b[i]);
    if(note)note.textContent='镜像校验通过: "'+name+'"，payload '+isz+' 字节，文件 '+f.size+' 字节'
      +(isz+64<f.size?'（含 128 KiB 对齐填充）':'');
    if(btn)btn.disabled=false;
  };
  rd.onerror=function(){bad('读取文件失败');};
  rd.readAsArrayBuffer(f);
}
function doBwUpdate(){
  var f=$('upgfile');if(!f||!f.files[0]){notice('请先选择 bootweb-g7615.uImage');return;}
  busy(true);notice('正在更新 BootWeb...');
  postFile('/api/update_bootweb',f.files[0],null).then(function(j){
    busy(false);notice(j.ok?(j.msg||'更新完成，请重启'):('失败: '+j.msg));
  }).catch(function(j){busy(false);notice('更新失败: '+(j.msg||'传输中断'));});
}
function doBootOem(){
  if(!confirm('确认保存单次原厂启动标记并立即重启？BootWeb 会保留，后续可按住 WiFi / LED 键返回恢复台。'))return;
  busy(true);postJSON('/api/boot_oem').then(function(j){busy(false);notice(j.ok?(j.msg||'正在重启进入原厂系统'):('失败: '+j.msg));})
    .catch(function(e){busy(false);notice('请求失败');});
}
function doRestoreOem(){
  if(!confirm('确认卸载 BootWeb 并恢复原厂 U-Boot 引导？\n若曾「重建 UBI」，请先在「分区刷写」还原 mtd8 ~ mtd11 的原厂备份。'))return;
  busy(true);postJSON('/api/restore_oem_boot').then(function(j){busy(false);notice(j.ok?(j.msg||'正在重启回原厂系统'):('失败: '+j.msg));})
    .catch(function(e){busy(false);notice('请求失败');});
}
function doReboot(){
  if(!confirm('确认立即重启设备？'))return;
  postJSON('/api/reboot').then(function(j){notice(j.ok?(j.msg||'设备正在重启'):('失败: '+j.msg));}).catch(function(){notice('请求失败');});
}
function loadInfo(){
  getJSON('/api/info').then(function(d){
    ST=d;/* 本固件为 HX5/G7615 专用构建，API idx 0 = 原厂 mtd1，偏移固定 +1 */
    renderInfo();renderCards();logLine('设备信息已更新');
  }).catch(function(e){notice('读取设备信息失败: '+e.message);});
}
function init(){
  var unsupported=['vWhole','vRam','vDiag','sideTable','upgAdvBox','upgAddrLine','autoFix','bootcmdBuilder','bootcmdBox','upgFine','envBox','sysClrCard','sysForceLine','sysForceNote','advBox','bootcmdWarn','partInfo','pkg1','pkg2'];
  unsupported.forEach(function(id){setHidden(id,true);});
  for(var k in VIEW_MAP){var b=$(k);if(b)b.onclick=function(){switchView(this.id);};}
  var t=$('theme');if(t)t.onclick=function(){var dark=document.documentElement.dataset.theme==='dark';document.documentElement.dataset.theme=dark?'light':'dark';this.textContent=dark?'亮色':'暗色';};
  var e=$('boot');if(e)e.onclick=doBootOem;
  e=$('reboot');if(e)e.onclick=doReboot;
  e=$('sysFullGo');if(e)e.onclick=doUploadProbe;
  e=$('sysCommitGo');if(e)e.onclick=doCommit;
  e=$('sysFullFile');if(e)e.onchange=function(){
    var g=$('sysFullGo');if(g)g.disabled=!this.files[0];
    var c=$('sysCommitGo');if(c){c.disabled=true;}
    var p=$('sysProbe');if(p)p.hidden=true;
  };
  loadLayout();
  e=$('sysRamBootFile');if(e)e.onchange=function(){var g=$('sysRamBootGo');if(g)g.disabled=!this.files[0];};
  e=$('sysRamBootGo');if(e)e.onclick=doRamBoot;
  e=$('upgrade');if(e)e.onclick=doBwUpdate;
  e=$('upgfile');if(e)e.onchange=probeBwImg;
  e=$('bootOem');if(e)e.onclick=doBootOem;
  e=$('restoreOem');if(e)e.onclick=doRestoreOem;
  var desc=$('sysFullDesc');if(desc)desc.textContent='刷写分两步：先「上传并检测」（识别包类型、内核是否有独立分区、DTB 声明布局并提示写入涉及哪些原厂 mtd 分区），确认后再「确认写入」。写入位置按包内 DTB 声明，无声明自动探测；保护区 mtd1–6 永不写入。内核有独立分区时默认委托 bootcmd 引导（可切换）；内核在 UBI 卷内则固定 bootweb 读内存。检测到可利用的 UBI 卷时默认就地更新（只擦已用块），否则全量建区。';
  var upgNote=$('upgNote');if(upgNote)upgNote.textContent='上传 bootweb-g7615.uImage（4 KiB ~ 256 KiB），仅替换 mtd6 中的恢复引导块。';
  var cardHint=$('cardHint');if(cardHint)cardHint.innerHTML='每分区一张卡片：点「下载备份」保存原厂分区。<b>mtd2–mtd7</b>（others…kernel1）默认锁定，点「解锁刷写」后可上传原厂备份写回，用于恢复原厂；<b>mtd8–mtd11</b> 可直接上传还原。<b>mtd1 u-boot</b>（含 BTL 与 U-Boot 代码）始终只读，仅可备份。擦除块 128 KiB，起始/大小逐行对应原厂 <code>/proc/mtd</code>。mtd12 rootfs1 / mtd13 rootfs2 是内核从 UBI 卷虚拟的块设备，无独立 Flash 区域，不备份。U-Boot env 位于 <b>mtd1 u-boot</b> 尾部 <code>0x280000–0x300000</code>（512 KiB，块 20–23）；备份 mtd1 已含 env，但本页不单独解析或改写它。';
  renderPartNav();renderCards();switchView('vSys');loadInfo();
}
init();
