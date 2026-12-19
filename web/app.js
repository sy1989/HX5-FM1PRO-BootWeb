var ST={model:'',version:'',ubi_ready:false,fw_ok:false,oem_k1_ok:false,parts:[]};
/* API 的 parts[].idx 从 0 开始（u-boot=0）；原厂 /proc/mtd 从 mtd1 起是 u-boot，显示时 +1 */
var MTD_OFFSET=1;
var VIEW_MAP={vSys:'viewSys',vParts:'restoreSel',vTools:'viewTools'};
/* 原厂 /proc/mtd 的 mtd1–mtd11（mtd0 是整片 NAND 虚拟视图不列出；
   rootfs1/rootfs2 是 kernel 内子分区无独立 flash）。按 vid 有两套布局,
   /api/info 上报 pt_layout 后自动切换, 也可在分区刷写页右上角手动指定。 */
/* 标准布局 vid=155 HX5 / vid=141 移动 */
var OEM_PT_STD=[
  [1,'u-boot','0x00000000','3M','引导；env 在尾部 0x280000–0x300000 (512K)，只读'],
  [2,'others','0x00300000','2M','严格只读，仅备份'],
  [3,'parameter tags','0x00500000','2M','设备参数，严格只读，仅备份'],
  [4,'wlan','0x00700000','2M','Wi-Fi 校准，严格只读，仅备份'],
  [5,'usercfg','0x00900000','8M','原厂配置，严格只读，仅备份'],
  [6,'middle','0x01100000','6M','BootWeb 镜像与 zxbw_state 状态区'],
  [7,'kernel1','0x01700000','40M','原厂主系统，严格只读，不触碰'],
  [8,'kernel2','0x03f00000','40M','原厂第二套系统内核（FIT，与 kernel1 内容不同），可备份还原'],
  [9,'osgi1','0x06700000','50M','原厂应用区 A（UBI），与 osgi2 内容相同，可备份还原'],
  [10,'osgi2','0x09900000','50M','原厂应用区 B（UBI），与 osgi1 互为备份，可备份还原'],
  [11,'plugin_data','0x0cb00000','53M','原厂插件/应用数据区（UBI，含移动 appcore），可备份还原']
];
/* 电信布局 vid=91 P1N50: 11 裸分区, 分区号序≠地址序 */
var OEM_PT_TELECOM=[
  [1,'u-boot','0x00000000','3M','引导；env 在尾部 0x280000–0x300000 (512K)，只读'],
  [2,'others','0x00300000','2M','严格只读，仅备份'],
  [3,'parameter tags','0x00500000','4M','设备参数，严格只读，仅备份'],
  [4,'wlan','0x00900000','4M','Wi-Fi 校准，严格只读，仅备份'],
  [5,'usercfg','0x00d00000','8M','原厂配置，严格只读，仅备份'],
  [6,'framework','0x07700000','16M','原厂框架 A（UBI），可备份还原'],
  [7,'framework1','0x08700000','16M','原厂框架 B（UBI），可备份还原'],
  [8,'dbus','0x01500000','2M','原厂 dbus 参数区，严格只读，仅备份'],
  [9,'kernel1','0x01700000','48M','原厂主系统，严格只读，不触碰'],
  [10,'kernel2','0x04700000','48M','原厂第二套系统内核，可备份还原'],
  [11,'plugin_data','0x09700000','104M','原厂插件/应用数据区（UBI），可备份还原']
];
/* 联通布局 vid=141 产品串 ZXHN G7610: 11 分区, mtd 号序=地址序, 内核 48M */
var OEM_PT_UNICOM=[
  [1,'u-boot','0x00000000','3M','引导；env 在尾部 0x280000–0x300000 (512K)，只读'],
  [2,'others','0x00300000','2M','严格只读，仅备份'],
  [3,'parameter tags','0x00500000','2M','设备参数，严格只读，仅备份'],
  [4,'wlan','0x00700000','2M','Wi-Fi 校准，严格只读，仅备份'],
  [5,'usercfg','0x00900000','8M','原厂配置，严格只读，仅备份'],
  [6,'middle','0x01100000','6M','原厂配置/中间分区，可备份还原'],
  [7,'kernel1','0x01700000','48M','原厂主系统，严格只读，不触碰'],
  [8,'kernel2','0x04700000','48M','原厂第二套系统内核，可备份还原'],
  [9,'framework','0x07700000','16M','原厂框架 A，可备份还原'],
  [10,'framework1','0x08700000','16M','原厂框架 B，可备份还原'],
  [11,'plugin_data','0x09700000','104M','原厂插件/应用数据区（UBI），可备份还原']
];
var OEM_PT=OEM_PT_STD;  /* 当前生效表, 随布局切换; modeCheck/renderPartNav 均引用它 */
function mtdNo(i){return i+MTD_OFFSET;}
function notice(msg,kind){var e=$('notice');if(!e)return;e.hidden=!msg;e.textContent=msg||'';e.className=kind==='ok'?'ok':(kind==='bad'?'bad':'warning');}
/* 升级按钮旁的独立提示区: 与顶部 notice 分开, 成功/失败就地可见。
 * kind='good' 绿 / 'bad' 红 / 空为普通灰。 */
function upgNoteSet(msg,kind){var e=$('upgNote');if(!e)return;e.textContent=msg||'';e.className='hint'+(kind?(' '+kind):'');}
function switchView(key){
  var target=VIEW_MAP[key];if(!target)return;
  for(var k in VIEW_MAP){setHidden(VIEW_MAP[k],VIEW_MAP[k]!==target);var b=$(k);if(b)b.className=(k===key?'on':'');}
  setHidden('pnavGroup',key!=='vParts');
}
/* 分区显示顺序：按物理地址(off)升序。电信版 mtd 号序≠地址序
 * （如 framework=mtd6@0x7700000 排在 dbus=mtd8@0x1500000 之前），
 * 故显示按地址排；但 idx 保留真实 mtd 索引，供备份/刷写 ?mtd= 使用，
 * 绝不能拿显示序号当 mtd 参数，否则会刷错分区。 */
function displayParts(){
  var out=[];
  if(ST.parts&&ST.parts.length){
    out=ST.parts.map(function(p){
      var off=p.off;
      if(off===undefined||off===null){var r=OEM_PT[p.idx];off=r?parseInt(r[2],16):0;}
      return {idx:p.idx,name:p.name,size:p.size,off:off};
    });
  }else{
    out=OEM_PT.map(function(r,i){return {idx:i,name:r[1],size:parseSz(r[3]),off:parseInt(r[2],16)};});
  }
  out.sort(function(a,b){return a.off-b.off;});
  return out;
}
/* 侧边栏「分区列表」：按地址升序，mtd号 + 名称 + 大小，起始放 title，点击跳到对应卡片。 */
function renderPartNav(){
  var nav=$('pnav');if(!nav)return;nav.innerHTML='';
  displayParts().forEach(function(p){
    var n=p.idx+1;
    var a=document.createElement('a');a.href='#pc-mtd'+n;
    a.title='起始 0x'+p.off.toString(16)+' · 大小 '+fmtSz(p.size);
    a.innerHTML='<b>mtd'+n+'</b><span>'+p.name+'</span><i>'+fmtSz(p.size)+'</i>';
    nav.appendChild(a);
  });
}
function renderInfo(){
  renderPartNav();
  var brief=$('devBrief');if(brief)brief.textContent=ST.model+' · '+(ST.version||'v0.2');
  var fw=$('sysFullNote');if(fw)fw.textContent=ST.ubi_ready?'UBI 已就绪，可勾选利用之前 UBI 卷就地更新。':'首次刷机直接上传，检测通过后确认写入。';
  var clr=$('sysClrGo'),clrNote=$('sysClrNote');
  if(clr)clr.disabled=!ST.ubi_ready;
  if(clrNote)clrNote.textContent=ST.ubi_ready?'':'当前 UBI 未就绪（未刷入 OpenWrt），无可清的 overlay';
}
function parseSz(s){var m=/^(\d+(?:\.\d+)?)\s*([MK])$/i.exec(s||'');if(!m)return 0;return Math.round(parseFloat(m[1])*(m[2].toUpperCase()==='M'?1048576:1024));}
/* 分区刷写策略：仅 mtd1(u-boot) 只读，其余分区直接可写 */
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
  /* 按地址升序显示; i=真实 mtd 索引(用于 DOM id/?mtd=/modeCheck), n=显示 mtd 号 */
  displayParts().forEach(function(p){
    var i=p.idx, n=i+1;
    var bootOnly=(i===0);                 /* mtd1 u-boot：含 BTL/代码，唯一只读区 */
    var canWrite=!bootOnly;               /* 仅 mtd1 不可写，其余分区直接可写 */
    var card=document.createElement('div');card.className='pc';card.id='pc-mtd'+n;
    var html='<div class="ph"><b>mtd'+n+' '+p.name+'</b><span class="sz">'+fmtSz(p.size)+'</span></div><div class="pd">';
    if(bootOnly)html+='含 BTL 与 U-Boot 代码，始终只读，仅可备份。';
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
    html+='<a class="btn btn-sec btn-right" href="/api/backup?mtd='+i+'">下载备份</a>';
    if(canWrite)html+='<div class="hint" id="mn'+i+'" style="margin-top:7px"></div>';
    html+='</div><div class="prow" id="rr'+i+'" hidden><progress class="pbar" id="rbar'+i+'" max="100" value="0"></progress><span class="hint" id="rst'+i+'"></span></div></div>';
    card.innerHTML=html;box.appendChild(card);
    if(canWrite){
      var f=$('rf'+i),sel=$('md'+i),b=$('rb'+i);
      f.onchange=function(){MODE_TOUCHED[i]=false;b.disabled=!modeCheck(i);}; /* 换文件后重新自动判别 */
      sel.onchange=function(){MODE_TOUCHED[i]=true;b.disabled=!modeCheck(i);}; /* 手动强制切换后锁定 */
      b.onclick=function(){restorePart(i);};
    }
  });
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
  busy(true);setHidden('rr'+i,false);
  $('rst'+i).className='hint';$('rst'+i).textContent='正在上传并还原 mtd'+n+' '+name+'...';
  var url='/api/restore_mtd?mtd='+i+(mode?'&mode='+mode:'');
  postFile(url,f,function(r){setProgress($('rbar'+i),r);}).then(function(j){
    busy(false);
    $('rst'+i).className='hint '+(j.ok?'good':'bad');
    $('rst'+i).textContent=j.ok?('✓ 写入成功：'+(j.msg||'还原完成')):('失败: '+j.msg);
    notice(j.ok?('mtd'+n+' '+name+' 写入成功，原厂分区已还原'):('还原失败: '+j.msg),j.ok?'ok':'bad');
  }).catch(function(j){busy(false);$('rst'+i).className='hint bad';$('rst'+i).textContent='失败: '+(j.msg||'传输中断');notice('还原失败','bad');});
}
/* 块号(128KiB) -> 覆盖的原厂 mtd 分区映射。基于 OEM_PT 预计算块区间，
 * UBI 区写入会整区重建，覆盖其中的 mtd8–11 全部原厂分区，必须如实标出。 */
var PT_BLKS=[];
function rebuildPtBlks(){
  PT_BLKS=OEM_PT.map(function(r){
    var off=parseInt(r[2],16),sz=parseInt(r[3])*1048576;
    return [r[0],r[1],off/131072,(off+sz)/131072];
  });
}
rebuildPtBlks();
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
function startM(blk){var m=(blk||0)*128/1024;return (+m.toFixed(3))+'M';}
function readModeLong(read){
  if(read==='pre')return 'BootWeb 启动前 nand read';
  if(read==='post')return 'BootWeb 启动后 nand read';
  return 'BootWeb 读内核';
}
function bootModeLong(read,bootm){
  return readModeLong(read)+(bootm==='bootweb'?' + BootWeb 直接 bootm':' + BootWeb 退出后 o 链 bootm');
}
function readNote(read,rawOk){
  if(!rawOk)return '由 BootWeb 读取内核（UBI 卷）';
  if(read==='pre')return 'BootWeb 启动前 nand read 内核分区';
  if(read==='post')return 'BootWeb 启动后 nand read 内核分区';
  return '由 BootWeb 读取内核';
}
function bootmNote(bootm){
  return bootm==='bootweb'?'由 BootWeb 直接 bootm':'BootWeb 退出后由 o 链 bootm';
}
function showPairNote(sys,prefix,read,bootm,rawOk){
  var rn=$(sys?'sysReadNote':'bmReadNote');
  var bn=$(sys?'sysBootmNote':'bmBootmNote');
  var tag=$(sys?'sysBootTag':'bmBootTag');
  if(rn)rn.textContent=readNote(read,rawOk);
  if(bn)bn.textContent=bootmNote(bootm);
  if(tag)tag.textContent=prefix||'';
}
function syncBootPair(rsel,bsel,rawOk,read,bootm,changed){
  if(!rsel||!bsel)return;
  rsel.dataset.rawOk=rawOk?'1':'0';
  var opPre=rsel.querySelector('option[value="pre"]');
  var opPost=rsel.querySelector('option[value="post"]');
  var ow=bsel.querySelector('option[value="bootweb"]');
  if(!rawOk&&read!=='web')read='web';
  if(read!=='pre'&&read!=='post')read='web';
  if(bootm!=='bootweb')bootm='ochain';
  /* 只有 nand 后读(post) 不能配 BootWeb 直接 bootm；bootm 选项始终可选。
   * 选 bootm=BootWeb 时若当前是 post 自动切到 web；选 post 时若 bootm=bootweb 自动切回 o 链 bootm。 */
  if(read==='post'&&bootm==='bootweb'){
    if(changed==='bootm')read='web';
    else bootm='ochain';
  }
  if(opPre)opPre.disabled=!rawOk;
  if(opPost){
    opPost.disabled=!rawOk||bootm==='bootweb';
    opPost.title=(rawOk&&bootm==='bootweb')?'BootWeb 启动后 nand read 只能由 o 链 bootm 引导；当前 bootm 为 BootWeb 直接 bootm':'';
  }
  if(ow){ow.disabled=false;ow.title='';}
  rsel.value=read;
  bsel.value=bootm;
}
function onPairChange(rsel,bsel,changed){
  if(!rsel||!bsel)return;
  var rawOk=rsel.dataset.rawOk!=='0';
  var read=(rsel.value==='pre'||rsel.value==='post')?rsel.value:'web';
  var bootm=(bsel.value==='bootweb')?'bootweb':'ochain';
  syncBootPair(rsel,bsel,rawOk,read,bootm,changed);
  var sys=(rsel.id==='sysPreloadSel');
  showPairNote(sys,
    sys?'已手动选择':'已手动选择（点「切换引导方式」后生效）',
    rsel.value,bsel.value,rawOk);
  var plan=$('sysPlan');if(sys&&plan&&!plan.hidden)updatePlan();
}
function loadLayout(){
  var st=$('sysLayoutSt'),psel=$('sysPreloadSel'),bsel=$('sysBootmSel');
  getJSON('/api/layout').then(function(j){
    if(!j||!j.ok)return;
    if(st){
      var ks=j.kern_start||0,kb=j.kern_blocks||0;
      var ltxt='kernel 从 '+startM(ks)+' 起 '+Math.round(kb*128/1024)+'M';
      if(j.rdata_blocks){
        ltxt+=' + rootfs 从 '+startM(j.rootfs_start||j.ubi_start)+' 起 '+Math.round(j.rootfs_blocks*128/1024)+'M'
          +' + rootfs_data 从 '+startM(j.rdata_start)+' 起 '+Math.round(j.rdata_blocks*128/1024)+'M'
          +'（UBI '+j.ubi_mb+'M）';
      }else{
        ltxt+=' + UBI 区 从 '+startM(j.ubi_start!=null?j.ubi_start:j.rootfs_start)+' 起 '+Math.round((j.ubi_blocks||j.rootfs_blocks)*128/1024)+'M';
      }
      st.textContent=ltxt;
    }
    var rm=(j.read==='pre'||j.read==='post')?j.read:'web';
    var bm=(j.bootm==='bootweb')?'bootweb':'ochain';
    var rawOk=(j.kernel_read==='rawfit');
    if(psel&&bsel)syncBootPair(psel,bsel,rawOk,rm,bm);
    showPairNote(true,'当前设备（从 env o 链推断）',rm,bm,rawOk);
  }).catch(function(){ if(st)st.textContent=''; });
}
var LAST_PROBE=null;
function pairState(){
  var psel=$('sysPreloadSel'),bsel=$('sysBootmSel');
  var rawOk=!!(psel&&psel.dataset.rawOk!=='0');
  var read=(psel&&(psel.value==='pre'||psel.value==='post'))?psel.value:'web';
  var bootm=(bsel&&bsel.value==='bootweb')?'bootweb':'ochain';
  if(read==='post'&&bootm==='bootweb')bootm='ochain';
  return {rawOk:rawOk,read:read,bootm:bootm};
}
function updatePlan(){
  var plan=$('sysPlan');if(!plan||!LAST_PROBE)return;
  var j=LAST_PROBE,st=pairState();
  plan.innerHTML='';
  function line(txt){var d=document.createElement('div');d.className='plan-ln';d.textContent=txt;plan.appendChild(d);}
  var hd=document.createElement('div');hd.className='plan-hd';hd.textContent='刷写计划（确认写入将执行）';plan.appendChild(hd);
  if(st.read==='web'&&st.bootm==='bootweb')
    line('BootWeb 读取内核后直接 bootm（o 链只负责启动 BootWeb）');
  else
    line('引导: '+readNote(st.read,st.rawOk)+'；'+bootmNote(st.bootm));
  var reuseChk=$('sysReuseChk'),reuseRow=$('sysReuseRow');
  var reuse=(reuseRow&&!reuseRow.hidden&&reuseChk&&!reuseChk.disabled&&reuseChk.checked);
  if(j.rdata_dedicated)
    line('UBI 写入: rootfs 分区写入包内单卷 rootfs UBI；rootfs_data 分区'
      +(reuse?'仅清空 overlay 已用块（保留 UBI 卷表）':'整区擦除并重建空 UBI 卷'));
  else
    line('UBI 写入: '+(reuse
      ?'利用已有相符 UBI 卷就地更新：重写 rootfs 卷，rootfs_data 卷仅清空 overlay 已用块（保留 UBI 卷表）'
      :(j.kern_in_ubi
        ?'整区擦除重建（合成 kernel/rootfs/rootfs_data 卷，旧 overlay 不保留）'
        :'整区擦除重建（合成 rootfs/rootfs_data 卷，旧 overlay 不保留）')));
  if(j.rdata_dedicated)
    line('rootfs_data 独立分区: '+(reuse
      ?'已有 UBI 卷，写入时仅清空 overlay 已用块（保留 UBI 卷表，内核重建空 overlay）'
      :(j.rdata_ubi_ok
        ?'已取消勾选：写入时整区擦除并重建空 rootfs_data 卷'
        :'无有效 UBI，写入时格式化并新建空 rootfs_data 卷（autoresize）')));
  if(j.kern_in_ubi)
    line('原厂 '+(j.kern_label||'kernel1')+' 分区只读保留，不写入');
  plan.classList.remove('hidden');
  plan.hidden=false;
}
function applyProbe(j){
  var psel=$('sysPreloadSel'),bsel=$('sysBootmSel'),pr=$('sysProbe'),go=$('sysCommitGo');
  var ply=$('sysProbeLayout');
  var reuseRow=$('sysReuseRow'),reuseChk=$('sysReuseChk'),reuseSt=$('sysReuseSt');
  LAST_PROBE=j;
  var kiu=!!j.kern_in_ubi;
  function partSize(blocks,partMb){
    return (partMb || Math.round(blocks*128/1024))+'M';
  }
  function targets(j){
    var a=[];
    if(j.rdata_blocks){
      a.push('rootfs 从 '+startM(j.rootfs_start||j.ubi_start)+' 起 '+partSize(j.rootfs_blocks,j.rootfs_part_mb));
      a.push('rootfs_data 从 '+startM(j.rdata_start)+' 起 '+partSize(j.rdata_blocks,j.rdata_part_mb));
    }else{
      var nm=j.ubi_label||'UBI';
      if(nm==='rootfs+rootfs_data')nm='UBI';
      if(nm!=='ubi'&&nm!=='UBI'&&nm!=='rootfs')nm+='（UBI 区）';
      a.push(nm+' 从 '+startM(j.ubi_start)+' 起 '+partSize(j.ubi_blocks,j.ubi_part_mb));
    }
    return a.join(' + ');
  }
  var kindTxt=kiu
      ?'UBI 内核卷（原厂 '+(j.kern_label||'kernel1')+' 只读保留）'
      :(j.kind==='combo'?'FIT+UBI（内核独立分区）':'UBI 型固件（内核在 UBI 卷内）');
  var txt='识别: '+kindTxt+'；'+(kiu
      ?'内核 '+j.kern_mb+'M + rootfs 合成 UBI 写入 '+j.ubi_mb+'M'
      :'内核 '+j.kern_mb+'M，UBI '+j.ubi_mb+'M');
  var ubiWhole=Math.round(j.ubi_blocks*128/1024)+'M';
  var lay;
  if(kiu){
    lay='写入布局: '+targets(j)
      +'（UBI 整区 '+ubiWhole+'，写入 '+j.ubi_mb+'M，整区重建）；原厂 '
      +(j.kern_label||'kernel1')+' 从 '+startM(j.kern_start)+' 起 '
      +partSize(j.kern_blocks,j.kern_part_mb)+' 只读保留，不写入';
  }else if(j.kind==='combo'){
    lay='写入布局: '+(j.kern_label||'kernel')+' 从 '+startM(j.kern_start)+' 起 '
      +partSize(j.kern_blocks,j.kern_part_mb)+'（写入 '+j.kern_mb+'M） + '+targets(j)
      +'（UBI 整区 '+ubiWhole+'，写入 '+j.ubi_mb+'M）';
  }else{
    lay='写入布局: '+targets(j)
      +'（UBI 整区 '+ubiWhole+'，写入 '+j.ubi_mb+'M，整区重建）；不写 kernel 分区';
  }
  if(j.rdata_dedicated){
    lay+='；rootfs 为 SquashFS 只读 ubiblock（overlay 在 rootfs_data）；独立 rootfs_data 分区'
      +(j.rdata_ubi_ok?'已有 UBI 卷，默认仅清空 overlay 已用块（取消勾选则整区擦除重建）':'无有效 UBI，刷写时整区格式化并新建空 rootfs_data 卷');
  }
  if(pr){pr.hidden=false;pr.textContent=txt;}
  if(ply){ply.hidden=false;ply.textContent=lay;}
  if(reuseRow){
    var canReuse=!!(j.kind==='combo'&&j.kernel_part);
    if(canReuse){
      reuseRow.hidden=false;
      if(j.ubi_ok){
        if(reuseChk){reuseChk.disabled=false;reuseChk.checked=true;}
        if(reuseSt){
          reuseSt.className='hint good';
          reuseSt.textContent=j.rdata_dedicated
            ?'现有 rootfs_data UBI 与固件相符：仅清空 overlay 已用块（保留 UBI 卷表）；取消勾选则整区擦除重建'
            :'现有 UBI 与固件相符：重写 rootfs，rootfs_data 卷仅清空 overlay 已用块（保留 UBI 卷表）；取消勾选则整区擦除重建';
        }
      }else{
        if(reuseChk){reuseChk.disabled=true;reuseChk.checked=false;}
        if(reuseSt){
          reuseSt.className='hint bad';
          if(j.rdata_dedicated)
            reuseSt.textContent='rootfs_data 分区无有效 UBI 卷：将整区擦除并新建空 rootfs_data 卷';
          else
            reuseSt.textContent=j.ubi_msg
              ?'NAND 现有 UBI 与固件 DTS 不符（'+j.ubi_msg+'），将整区擦除重建'
              :'固件包为现成 UBI 镜像，不复用现有卷表，按镜像整区擦除重建写入';
        }
      }
    }else{
      reuseRow.hidden=true;
      if(reuseChk){reuseChk.disabled=false;reuseChk.checked=false;}
      if(reuseSt)reuseSt.textContent='';
    }
  }
  var rawOk=!!(j.pre_ok||j.post_ok);
  var rdDef=(j.read_default==='pre'||j.read_default==='post')?j.read_default:'web';
  var bmDef=j.bootm_default==='bootweb'?'bootweb':'ochain';
  if(psel&&bsel)syncBootPair(psel,bsel,rawOk,rdDef,bmDef);
  if(psel)psel.disabled=!rawOk;
  if(bsel)bsel.disabled=false;
  showPairNote(true,'检测后自动选择',(psel&&psel.value)||'web',(bsel&&bsel.value)||'ochain',rawOk);
  var fn=$('sysFullNote');
  if(fn)fn.textContent=kiu
    ?'内核与 rootfs 合成 UBI 写入，整区重建；原厂 '+(j.kern_label||'kernel1')+' 分区只读保留（不写入）。'
    :'检测完成，请核对上方识别结果、写入布局与引导方式。';
  if(go){go.disabled=false;}
  updatePlan();
}
function doUploadProbe(){
  var f=$('sysFullFile');
  if(!f||!f.files[0]){notice('请先选择 OpenWrt 固件');return;}
  var go=$('sysCommitGo');if(go){go.disabled=true;}
  var pr=$('sysProbe');if(pr){pr.hidden=true;}
  var ply=$('sysProbeLayout');if(ply){ply.hidden=true;}
  var reuseRow=$('sysReuseRow');if(reuseRow)reuseRow.hidden=true;
  setHidden('sysPlan',true);
  busy(true);setHidden('sysFullRow',false);
  $('sysFullSt').className='hint';$('sysFullSt').textContent='正在上传固件并检测...';
  postFile('/api/upload_fw',f.files[0],function(r){setProgress($('sysFullBar'),r);}).then(function(j){
    busy(false);
    if(j.ok){
      $('sysFullSt').className='hint good';
      $('sysFullSt').textContent='检测通过，请核对下方信息后点「确认写入」';
      applyProbe(j);
    }else{
      $('sysFullSt').className='hint bad';
      $('sysFullSt').textContent='检测失败: '+j.msg;notice('固件检测未通过: '+j.msg,'bad');
    }
  }).catch(function(j){busy(false);$('sysFullSt').className='hint bad';$('sysFullSt').textContent='失败: '+(j.msg||'传输中断');notice('上传失败','bad');});
}
function doCommit(){
  var psel=$('sysPreloadSel'),bsel=$('sysBootmSel');
  var read=(psel&&(psel.value==='pre'||psel.value==='post'))?psel.value:'web';
  var bootm=(bsel&&bsel.value==='bootweb')?'bootweb':'ochain';
  if(read==='post'&&bootm==='bootweb')read='web';
  var reuseChk=$('sysReuseChk'),reuseRow=$('sysReuseRow');
  var reuse=(reuseRow&&!reuseRow.hidden&&reuseChk&&!reuseChk.disabled&&reuseChk.checked)?1:0;
  var bootTxt=bootModeLong(read,bootm);
  var dedRdata=!!(LAST_PROBE&&LAST_PROBE.rdata_dedicated);
  var reuseTxt=dedRdata
    ?(reuse?'写入方式: 保留现有 rootfs_data UBI 卷表，仅清空 overlay 已用块':'写入方式: rootfs_data 分区整区擦除并重建空 UBI 卷')
    :(reuse?'写入方式: 利用已有 UBI 卷就地更新（重写 rootfs，仅清空 rootfs_data overlay 已用块）':'写入方式: UBI 区整区擦除重建（旧 overlay 不保留）');
  if(!confirm('确认写入固件？\n'+reuseTxt+'；引导方式: '+bootTxt+'。\n过程中请勿断电。'))return;
  busy(true);setHidden('sysFullRow',false);
  $('sysFullSt').className='hint';$('sysFullSt').textContent='正在写入 Flash，请勿断电...';
  postJSON('/api/flash_commit?read='+read+'&bootm='+bootm+'&reuse='+reuse).then(function(j){
    busy(false);
    if(j.ok){
      $('sysFullSt').className='hint good';
      $('sysFullSt').textContent='✓ 写入成功：'+(j.msg||'刷写完成，请重启');
      notice('✓ 写入成功！固件已写入并校验通过，请点击左侧「重启」进入新系统','ok');
    }else{
      $('sysFullSt').className='hint bad';
      $('sysFullSt').textContent='写入失败: '+j.msg;
      notice('写入失败: '+j.msg,'bad');
    }
    loadInfo();loadLayout();
  }).catch(function(j){busy(false);$('sysFullSt').className='hint bad';$('sysFullSt').textContent='失败: '+(j.msg||'传输中断');notice('刷写失败','bad');});
}
/* 清空配置（清 overlay）：只释放 rootfs_data 已映射的块，不换固件、不重建
 * UBI、不动 kernel/rootfs/卷表。等价 factoryreset，重启后内核重建空 overlay。 */
function doClearOverlay(){
  if(!confirm('确认清空配置（清 overlay）？\n\n只丢掉 rootfs_data 里映射过的块（同一 UBI 的 rootfs_data 卷，或独立 rootfs_data UBI 分区）：kernel、rootfs、layout 卷表和其他卷都不动，不重建 UBI。\n效果等同系统里的 factoryreset：配置、装过的软件包、/etc 改动全部回到默认，重启后由内核重建空 overlay。\n\n不可恢复，确认继续？'))return;
  busy(true);setHidden('sysClrRow',false);setProgress($('sysClrBar'),0);
  $('sysClrSt').textContent='正在清空 overlay...';$('sysClrNote').textContent='';
  postJSON('/api/clear_overlay').then(function(j){
    busy(false);setProgress($('sysClrBar'),1);
    if(j.ok){
      $('sysClrSt').className='hint good';$('sysClrSt').textContent='✓ '+(j.msg||'已清空 overlay');
      $('sysClrNote').textContent='释放 '+(j.freed||0)+' 个块';
      notice('✓ 已清空 overlay（释放 '+(j.freed||0)+' 块），请重启恢复默认配置','ok');
      loadInfo();
    }else{
      $('sysClrSt').className='hint bad';$('sysClrSt').textContent='失败: '+(j.msg||'未知错误');
      notice('清空 overlay 失败: '+(j.msg||''),'bad');
    }
  }).catch(function(j){busy(false);$('sysClrSt').className='hint bad';$('sysClrSt').textContent='失败: '+(j.msg||'传输中断');notice('清空 overlay 失败','bad');});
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
  var bad=function(m){upgNoteSet('镜像无效: '+m,'bad');if(btn)btn.disabled=true;};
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
    /* 这是浏览器本地校验(仅证明文件合法、可点升级), 不是设备写入结果。
     * 措辞必须明确"尚未写入", 否则容易被误读成升级已成功。 */
    upgNoteSet('文件校验通过（本地）："'+name+'"，payload '+isz+' 字节'
      +(isz+64<f.size?'（含 128 KiB 对齐填充）':'')
      +' —— 尚未写入设备，请点「升级 bootweb」按钮。');
    if(btn)btn.disabled=false;
  };
  rd.onerror=function(){bad('读取文件失败');};
  rd.readAsArrayBuffer(f);
}
function doBwUpdate(){
  var f=$('upgfile');if(!f||!f.files[0]){upgNoteSet('请先选择 bootweb-g7615.uImage','bad');return;}
  busy(true);upgNoteSet('正在写入 BootWeb 到 mtd1，请勿断电...');
  postFile('/api/update_bootweb',f.files[0],null).then(function(j){
    busy(false);upgNoteSet(j.ok?(j.msg||'更新完成，请重启'):('失败: '+j.msg),j.ok?'good':'bad');
  }).catch(function(j){busy(false);upgNoteSet('更新失败: '+(j.msg||'传输中断'),'bad');});
}
function doBootInstalled(){
  if(!confirm('确认启动系统？（通常不重启设备）\n\n'
    +'• 未装第三方系统（原厂）：直接退出 BootWeb，交回原厂引导启动原厂系统。\n'
    +'• 已装第三方系统：加载当前内核后 bootm 启动；开机时的 o 脚本已有后续 bootm 时交回 U-Boot 执行；没有则 BootWeb 直接 bootm。\n'
    +'• 若点过「恢复原厂引导」但本次开机仍是旧的第三方 o 脚本，将自动重启设备以重新读取已恢复的 env 引导。\n\n'
    +'页面随后会断开。'))return;
  busy(true);postJSON('/api/boot_installed').then(function(j){busy(false);notice(j.ok?(j.msg||'正在引导系统'):('失败: '+j.msg),j.ok?'ok':'bad');})
    .catch(function(e){busy(false);notice('请求失败');});
}
function doRestoreOem(){
  /* 卸载选项在两个视图都能操作：分区刷写页 restoreSaveenvParts 与 bootweb/env 页 restoreSaveenv。
   * 取被勾选的那个（两者由 wireRestoreChk 联动，正常一致）；分区刷写页现在可见时以它为准。 */
  var rp=$('restoreSaveenvParts'),rs=$('restoreSaveenv');
  var partsVisible=$('restoreSel')&&!$('restoreSel').hidden;
  var restore=(partsVisible&&rp)?rp.checked:((rs?rs.checked:(rp?rp.checked:true)));
  if(!confirm('确认卸载 BootWeb 并恢复原厂引导？\n\n'
    +'注意：卸载后 BootWeb 将无法使用，也无法再启动第三方系统（OpenWrt 等）！\n'
    +'请先确认已把原厂其他分区（如 mtd8 ~ mtd11）刷回原厂备份；若曾「重建 UBI」，请先在「分区刷写」还原。\n\n'
    +'将执行：'+(restore?'还原 bootzpon 劫持（改回原厂 bootzpon）→ ':'保留 bootzpon 劫持（不撤销）→ ')
    +'还原原厂 U-Boot env（不擦除 mtd6；原厂 bootcmd 恢复后不会再从 mtd6 启动），完成后自动重启进入原厂系统。'))return;
  busy(true);notice(restore?'正在还原 bootzpon 劫持并卸载 BootWeb...':'正在卸载 BootWeb（保留 bootzpon 劫持）...');
  postJSON('/api/restore_oem_boot?restore_saveenv='+(restore?1:0)).then(function(j){busy(false);notice(j.ok?(j.msg||'正在重启回原厂系统'):('失败: '+j.msg),j.ok?'ok':'bad');})
    .catch(function(e){busy(false);notice('请求失败');});
}
function doRestoreBootOem(){
  if(!confirm('确认恢复原厂引导？\n\n'
    +'将把 env 的 o 引导链复位为「安装 BootWeb 时」的初始状态：只启动 BootWeb，不再读取/引导第三方内核（OpenWrt），并清空内核读法记录 kstart/klen/kmode（视为原厂系统）。\n'
    +'用途：在「分区刷写」把原厂分区（kernel1 / mtd8 等）刷回后，恢复引导以便下次重启进原厂系统。\n\n'
    +'保留项：BootWeb 本体、bootzpon 劫持均不改动；不会自动重启，请稍后手动点左侧「重启」。'
    +'重启后 BootWeb 会检测到原厂内核有效并自动进入原厂系统。'))return;
  busy(true);postJSON('/api/restore_boot_oem').then(function(j){busy(false);notice(j.ok?(j.msg||'引导已恢复，请点左侧「重启」'):('失败: '+j.msg),j.ok?'ok':'bad');})
    .catch(function(e){busy(false);notice('请求失败');});
}
function doSyzygyRestore(){
  var fi=$('syzygyImg'),f=fi&&fi.files[0];
  var msg;
  if(f){
    msg='确认全新安装 Syzygy 改版引导？\n\n'
      +'已选择镜像 '+f.name+'，将校验后写入 A 槽 (blk14-15) 与 B 槽 (blk17-18)（跳坏块写入，任一槽成功即可用），并重建他的 env（o=run m6_a; run m6_b 与全部 m6_* 变量，删除本引导的 o/kstart/klen/kmode 等状态）→ 自动重启进入他的引导。\n'
      +'适用场景：此前未装过 Syzygy 引导（B 槽无备份），用 Syzygy(自闭) G7615 U-Boot 发布的镜像直接安装。\n'
      +'注意：恢复后本 BootWeb 不再接管开机流程；bootcmd 原厂值与 bootzpon 劫持两家一致，均不受影响。';
  }else{
    msg='确认恢复 Syzygy 改版引导？\n\n'
      +'将执行：校验 B 槽 (blk17-18) 他的备份镜像完好 → 复制回 A 槽 (blk14-15) → 重建他的 env（o=run m6_a; run m6_b 与全部 m6_* 变量，删除本引导的 o/kstart/klen/kmode 等状态）→ 自动重启进入他的引导。\n'
      +'适用场景：此前用 bootweb-migrate.uImage 从 Syzygy 引导迁移过来（B 槽留有他的原样备份）。注意 A 槽现在是本引导的迁移镜像，不能作源，所以不选镜像时只认 B 槽。\n'
      +'若 B 槽无有效镜像（如从未装过 Syzygy 引导），请在本按钮上方选择 Syzygy(自闭) G7615 U-Boot 镜像文件走「全新安装」。\n'
      +'注意：恢复后本 BootWeb 不再接管开机流程；bootcmd 原厂值与 bootzpon 劫持两家一致，均不受影响。';
  }
  if(!confirm(msg))return;
  busy(true);notice(f?'正在全新安装 Syzygy 引导（镜像写入 A/B 双槽 + env 重建）...':'正在恢复 Syzygy 引导（B 槽 → A 槽 + env 重建）...');
  var req=f?postFile('/api/syzygy_restore',f,null):postJSON('/api/syzygy_restore');
  req.then(function(j){busy(false);notice(j.ok?(j.msg||'恢复完成，设备正在重启'):('失败: '+j.msg),j.ok?'ok':'bad');})
    .catch(function(e){busy(false);notice('请求失败');});
}
function doReboot(){
  if(!confirm('确认立即重启设备？'))return;
  postJSON('/api/reboot').then(function(j){notice(j.ok?(j.msg||'设备正在重启'):('失败: '+j.msg),j.ok?'ok':'bad');}).catch(function(){notice('请求失败');});
}
/* 绑定 bootcmd / env / state 面板 */
function wireEnvTools(){
  /* 卸载劫持勾选框在两个视图联动：分区刷写页 restoreSaveenvParts <-> bootweb/env 页 restoreSaveenv */
  var rp=$('restoreSaveenvParts'),rs=$('restoreSaveenv');
  if(rp&&rs){
    rp.checked=rs.checked;
    rp.onchange=function(){rs.checked=rp.checked;};
    rs.onchange=function(){rp.checked=rs.checked;};
  }
  var s=$('stateRead');if(s)s.onclick=stateLoad;
  var b=$('oChainRead');if(b)b.onclick=function(){oChainLoad(false);};
  b=$('oChainWrite');if(b)b.onclick=doOChainWrite;
  b=$('envRead');if(b)b.onclick=envLoad;
  b=$('envExport');if(b)b.onclick=doEnvExport;
  b=$('envTextWrite');if(b)b.onclick=doEnvTextWrite;
  b=$('envImgExport');if(b)b.onclick=doEnvImgExport;
  b=$('envImgFile');if(b)b.onchange=chkEnvImgFile;
  b=$('envImgWrite');if(b)b.onclick=doEnvImgWrite;
}
/* ---- o 链 / env / state 面板 ---- */
function oChainLoad(quiet){
  getJSON('/api/o').then(function(j){
    var t=$('oChain');if(t)t.value=j.o||'';
    var n=$('oChainNote');if(n)n.textContent=(j.env_crc_ok?'env CRC 正常':'env CRC 异常！写入会被拒绝')+(quiet?'（已重新读取）':'');
    var w=$('oChainWrite');if(w)w.disabled=!j.env_crc_ok;
  }).catch(function(e){var n=$('oChainNote');if(n)n.textContent='读取失败: '+e.message;});
}
function doOChainWrite(){
  var t=$('oChain');if(!t)return;
  var v=t.value;
  if(!confirm('确认写入自定义运行链（env 的 o 变量）？\n\n'+v+'\n\n只改 o，其余 env 变量（含原厂 bootcmd）保留。\n开机 bootzpon 会执行 run o，写错可能无法启动。'))return;
  var n=$('oChainNote');if(n)n.textContent='写入中…';
  postText('/api/o',v).then(function(j){
    if(n)n.textContent=j.msg||(j.ok?'已写入':'失败');
    oChainLoad(true);
  }).catch(function(){if(n)n.textContent='请求失败';});
}
function envLoad(){
  fetch('/api/env/text',{cache:'no-store'}).then(function(r){return r.text();}).then(function(txt){
    var t=$('envText');if(t)t.value=txt;
    var n=$('envNote');if(n)n.textContent='已读出 '+txt.split('\n').filter(function(x){return x;}).length+' 个变量';
    var w=$('envTextWrite');if(w)w.disabled=false;
  }).catch(function(e){var n=$('envNote');if(n)n.textContent='读取失败: '+e.message;});
}
function doEnvTextWrite(){
  var t=$('envText');if(!t)return;
  if(!t.value.trim()){notice('env 文本为空，拒绝写入');return;}
  if(!confirm('确认整块替换 env 变量？\n\n不在文本里的变量会消失（MAC 自动保留）。\n写入前校验 CRC，写错可能无法启动。\n\n注意：引导链位于 env 的 o 变量，不在 bootcmd；整区导入会按文本原样写入 o。bootcmd 保持原厂值，不要在这里塞引导链。'))return;
  var n=$('envTextNote');if(n)n.textContent='写入中…';
  postText('/api/env/text',t.value).then(function(j){
    if(n)n.textContent=j.msg||(j.ok?'已写入':'失败');
    if(j.ok)envLoad();
  }).catch(function(){if(n)n.textContent='请求失败';});
}
function doEnvExport(){window.location.href='/api/env/export';}
function chkEnvImgFile(){
  var f=$('envImgFile'),w=$('envImgWrite'),n=$('envImgNote');
  if(!f||!w)return;
  var file=f.files[0];
  if(!file){w.disabled=true;if(n)n.textContent='';return;}
  var ok=(file.size===524288);
  w.disabled=!ok;
  if(n)n.textContent=ok?('文件 '+fmtSz(file.size)+'，可刷写'):('大小必须是 512 KiB（524288 字节），当前 '+file.size+' 字节');
}
function doEnvImgExport(){
  window.location.href='/api/env/image';
  var n=$('envImgExportNote');if(n)n.textContent='已开始下载 512 KiB 镜像（好块紧凑顺序）';
}
function doEnvImgWrite(){
  var f=$('envImgFile');if(!f||!f.files[0])return;
  var file=f.files[0];
  if(file.size!==524288){notice('env 镜像必须是 512 KiB');return;}
  if(!confirm('确认把 '+file.name+' 刷入 env 整区？\n\n镜像按好块紧凑顺序写入，里面的 MAC / bootcmd / mtdparts 会原样覆盖。\n刷坏 env 只能串口救援，务必先导出当前镜像留底。'))return;
  var n=$('envImgNote'),row=$('envImgProgRow'),bar=$('envImgBar'),pnote=$('envImgProgNote');
  if(n)n.textContent='上传中…';if(row)row.hidden=false;
  postFile('/api/env/image',file,function(r){setProgress(bar,r);if(pnote)pnote.textContent='写入中 '+Math.round(r*100)+'%';})
    .then(function(j){
      if(n){n.className='hint '+(j.ok?'good':'bad');n.textContent=j.ok?('✓ 写入成功：'+(j.msg||'刷写完成')):('失败: '+j.msg);}
      if(pnote){pnote.className='hint '+(j.ok?'good':'bad');pnote.textContent=j.ok?'✓ 完成':('失败: '+(j.msg||''));}
      if(j.ok&&bar)bar.value=100;
      oChainLoad(true);envLoad();
    }).catch(function(e){if(n)n.textContent='请求失败: '+(e.msg||'');});
}
function stateLoad(){
  var o=$('stateOut');if(o)o.textContent='查询中…';
  getJSON('/api/state').then(function(j){
    var mode={0:'owrt 正常',1:'oem 一次性',2:'bootweb 一次性'}[j.mode]||('未知('+j.mode+')');
    var lock={0:'auto 探测',1:'oem 锁',2:'compact 锁'}[j.layout_lock]||('未知('+j.layout_lock+')');
    var kmod={rawfit:'独立裸 FIT 分区',ubi:'统一 UBI 内的 kernel 卷',probe:'未记录(探测)'}[j.kernel_read]||j.kernel_read;
    var inst={ubi:'已装第三方（UBI kernel 卷）',rawfit:'已装第三方（kernel1 裸 FIT）',oem:'未装第三方（原厂系统）',none:'无可用系统'}[j.installed]||j.installed;
    var mib=function(b){return (b/1048576).toFixed(2)+' MiB';};
    var recLine=' 记录的内核区: ';
    if(j.kernel_read!=='probe' && j.kern_start && j.kern_len){
      recLine+='起点 0x'+j.kern_start.toString(16)+'  长度 '+mib(j.kern_len)
        +'  (0x'+j.kern_len.toString(16)+')  读法 '+kmod;
    }else{
      recLine+='(未记录 —— 按 flash 现状探测)';
    }
    var cmpLine='';
    if(j.kernel_read!=='probe' && j.kern_len){
      var rb=j.kern_len/131072, rs=j.kern_start/131072;
      if(j.kernel_read==='ubi'){
        cmpLine='  与运行时对照: 记录 UBI 区 '+rs+'+'+rb+' 块 vs 运行时 '+j.ubi_start_blk+'+'+j.ubi_blocks+' 块 '
          +((rs===j.ubi_start_blk&&rb===j.ubi_blocks)?'一致':'不一致');
      }else{
        cmpLine='  与运行时对照: 记录内核区 '+rs+'+'+rb+' 块 vs 运行时 '+j.kern_start_blk+'+'+j.kern_blocks+' 块 '
          +((rs===j.kern_start_blk&&rb===j.kern_blocks)?'一致':'不一致');
      }
    }
    var rd=(j.read==='pre'||j.read==='post')?j.read:'web';
    var bm=(j.bootm==='bootweb')?'bootweb':'ochain';
    var lines=[
      '系统        : '+inst,
      '启动模式    : '+mode,
      'MAC / SN    : '+(j.mac_valid?j.mac:'(MAC 无效)')+' / '+(j.sn||'(空)'),
      '引导方式    : '+bootModeLong(rd,bm)
        +'   RAM 内核: '+(j.kernel_loaded?'已加载':'未加载'),
      'env o 链    : '+(j.o||'(空)'),
      '下一步      : '+(j.o_has_bootm?'退出后由 env o 的下一条 bootm 引导':'无后续 bootm（BootWeb 加载后直接 bootm）'),
      '内核读法    : '+j.kernel_read+'   (原厂 kernel1 '+(j.oem_k1_ok?'有效':'无效')+', UBI 固件 '+(j.fw_ok?'有效':'无效')+')',
      recLine
    ];
    if(cmpLine)lines.push(cmpLine);
    lines.push(
      '运行时布局  : kernel '+j.kern_start_blk+'+'+j.kern_blocks+' 块 ('+mib(j.kern_blocks*131072)+'), rootfs '+j.rootfs_start_blk+'+'+j.rootfs_blocks+' 块 ('+mib(j.rootfs_blocks*131072)+')'
        +(j.rdata_blocks?', rootfs_data '+j.rdata_start_blk+'+'+j.rdata_blocks+' 块 ('+mib(j.rdata_blocks*131072)+')':'')
        +', UBI 整区 '+j.ubi_blocks+' 块 ('+mib(j.ubi_blocks*131072)+')',
      '状态标志    : 布局 '+lock+'   read='+rd+'   bootm='+bm+'   UBI 重建 '+(j.ubi_rebuilt?'是':'否'),
      'env         : CRC '+(j.env_crc_ok?'正常':'异常'),
      '',
      'bootcmd     : '+(j.bootcmd||'(空)')
    );
    if(o)o.textContent=lines.join('\n');
    var n=$('stateNote');if(n)n.textContent='已更新';
  }).catch(function(e){if(o)o.textContent='查询失败: '+e.message;});
}
/* 分区刷写页右上角布局切换：自动(按 vid+产品串)/标准/电信/联通。
 * 后端仅内存态生效，刷新页面仍持有；重启后回到自动识别。 */
function applyPtableInfo(d){
  var lay=(d.pt_layout==='telecom')?'telecom':((d.pt_layout==='unicom')?'unicom':'std');
  OEM_PT=(lay==='telecom')?OEM_PT_TELECOM:((lay==='unicom')?OEM_PT_UNICOM:OEM_PT_STD);
  rebuildPtBlks();
  var sel=$('ptableSel');if(sel)sel.value=d.pt_manual?lay:'auto';
  var note=$('ptableNote');
  if(note){
    var vid=(d.pt_vid?('vid='+d.pt_vid):'未读到 vid');
    var desc=(lay==='telecom')?'电信 P1N50（kernel1=mtd9 48M / kernel2=mtd10 48M）':
             ((lay==='unicom')?'联通 G7615（kernel1=mtd7 48M / kernel2=mtd8 48M）':
              '标准 HX5/移动（kernel1=mtd7 40M / kernel2=mtd8 40M）');
    note.hidden=false;
    note.textContent='当前分区布局：'+desc+'；'+vid+(d.pt_manual?' · 手动指定（仅本次有效，重启后恢复自动识别）':' · 自动识别')
      +'。下方卡片、备份与刷写目标均按此表。';
  }
}
function switchPtable(){
  var sel=$('ptableSel');if(!sel)return;
  var v=sel.value;
  var hint={auto:'按设备 vid + 产品串自动识别',std:'标准布局（HX5/移动 11 分区）',telecom:'电信布局（P1N50 11 分区）',unicom:'联通布局（G7615 联通版 11 分区）'}[v]||v;
  if(!confirm('切换原厂分区布局为「'+hint+'」？\n\n下方分区卡片、下载备份、写回目标都会按新布局的 mtd 表显示。请确认所选布局与设备原厂分区一致，写错分区可能无法恢复。\n\n此切换仅本次 BootWeb 运行有效，重启后恢复按 vid 自动识别。')){
    var cur=$('ptableSel');if(cur)applyPtableInfo(ST);return;
  }
  postJSON('/api/ptable?set='+encodeURIComponent(v)).then(function(j){
    if(!j||!j.ok){notice('布局切换失败：'+((j&&j.msg)||'请求失败'));if($('ptableSel'))applyPtableInfo(ST);return;}
    notice('分区布局已切换，卡片与备份目标已刷新','ok');
    applyPtableInfo(j);            /* 用响应里的 pt_layout 立即刷新, 不等 /api/info */
    loadInfo();                    /* 重新拉 parts 重渲染卡片 */
    renderPartNav();
  }).catch(function(e){notice('布局切换失败：'+e.message);if($('ptableSel'))applyPtableInfo(ST);});
}
function loadInfo(){
  getJSON('/api/info').then(function(d){
    ST=d;/* 本固件为 HX5/G7615 专用构建，API idx 0 = 原厂 mtd1，偏移固定 +1 */
    applyPtableInfo(d);
    renderInfo();renderCards();logLine('设备信息已更新');
  }).catch(function(e){notice('读取设备信息失败: '+e.message);});
}
/* ---- 引导方式独立切换 (read=web/pre/post × bootm=o链/BootWeb) ---- */
function bootModeLoad(){
  var ps=$('bmPreload'),bs=$('bmBootm'),btn=$('bmApply');
  getJSON('/api/state').then(function(j){
    if(!j||!j.ok)return;
    var inst=!!(j.installed&&j.installed!=='oem');
    var rawOk=(j.kernel_read==='rawfit');
    var rm=(j.read==='pre'||j.read==='post')?j.read:'web';
    var bm=(j.bootm==='bootweb')?'bootweb':'ochain';
    if(ps&&bs)syncBootPair(ps,bs,rawOk,rm,bm);
    if(ps)ps.disabled=!inst||!rawOk;
    if(bs)bs.disabled=!inst;
    if(btn)btn.disabled=!inst;
    showPairNote(false,inst?'当前设备（下次开机生效）':'未刷入第三方系统，不可切换',rm,bm,rawOk);
  }).catch(function(){});
}
function doBootModeSwitch(){
  var ps=$('bmPreload'),bs=$('bmBootm');
  if(!ps||!bs)return;
  var read=(ps.value==='pre'||ps.value==='post')?ps.value:'web';
  var bootm=(bs.value==='bootweb')?'bootweb':'ochain';
  if(read==='post'&&bootm==='bootweb')read='web';
  var rawOk=(ps.dataset.rawOk!=='0');
  var desc='内核读取: '+readNote(read,rawOk)+'\nbootm: '+bootmNote(bootm);
  if(!confirm('确认切换引导方式？\n\n'+desc+'\n\n只改写 env o 链（引导方式由 o 链形态决定），不碰 bootcmd、不写内核分区；下次开机生效。'))return;
  busy(true);
  postJSON('/api/boot_mode?read='+read+'&bootm='+bootm).then(function(j){
    busy(false);
    if(j&&j.ok){
      notice('✓ '+j.msg,'ok');
      showPairNote(false,'已切换（下次开机生效）',read,bootm,rawOk);
      bootModeLoad();stateLoad();
    }else{
      var m=(j&&j.msg)||'请求失败';
      notice('切换引导方式失败: '+m,'bad');
      var tag=$('bmBootTag');if(tag)tag.textContent='切换失败: '+m;
    }
  }).catch(function(e){busy(false);var m=(e&&e.msg)||'请求失败';notice('切换引导方式失败: '+m,'bad');var tag2=$('bmBootTag');if(tag2)tag2.textContent='切换失败: '+m;});
}
function init(){
  var unsupported=['vWhole','vRam','vDiag','sideTable','upgAdvBox','bootcmdBuilder','sysClrCard','sysForceLine','sysForceNote','advBox','bootcmdWarn','partInfo','pkg1','pkg2'];
  unsupported.forEach(function(id){setHidden(id,true);});
  for(var k in VIEW_MAP){var b=$(k);if(b)b.onclick=function(){switchView(this.id);};}
  var t=$('theme');if(t)t.onclick=function(){var dark=document.documentElement.dataset.theme==='dark';document.documentElement.dataset.theme=dark?'light':'dark';this.textContent=dark?'亮色':'暗色';};
  var e=$('boot');if(e){e.onclick=doBootInstalled;e.disabled=false;}   /* 设备级操作，页面加载即可用；busy() 会在忙时临时禁用 */
  e=$('reboot');if(e){e.onclick=doReboot;e.disabled=false;}
  e=$('dhcpChk');if(e)e.onchange=function(){
    postJSON('/api/dhcp?set='+(this.checked?1:0)).then(function(j){
      if(!j||!j.ok){notice('DHCP 开关失败：'+((j&&j.msg)||'请求失败'),'bad');return;}
      notice(j.msg,'ok');
    }).catch(function(err){notice('DHCP 开关失败：'+err.message,'bad');});
  };
  getJSON('/api/dhcp').then(function(j){if(j&&j.ok&&$('dhcpChk'))$('dhcpChk').checked=(j.dhcp===true);}).catch(function(){});
  e=$('ptableSel');if(e)e.onchange=switchPtable;
  e=$('sysFullGo');if(e)e.onclick=doUploadProbe;
  e=$('sysClrGo');if(e)e.onclick=doClearOverlay;
  e=$('sysCommitGo');if(e)e.onclick=doCommit;
  e=$('sysFullFile');if(e)e.onchange=function(){
    var g=$('sysFullGo');if(g)g.disabled=!this.files[0];
    var c=$('sysCommitGo');if(c){c.disabled=true;}
    var p=$('sysProbe');if(p)p.hidden=true;
  };
  (function(){var r=$('sysPreloadSel'),b=$('sysBootmSel');
    if(r&&b){r.onchange=function(){onPairChange(r,b,'read');};b.onchange=function(){onPairChange(r,b,'bootm');};}})();
  (function(){var r=$('bmPreload'),b=$('bmBootm');
    if(r&&b){r.onchange=function(){onPairChange(r,b,'read');};b.onchange=function(){onPairChange(r,b,'bootm');};}})();
  e=$('sysReuseChk');if(e)e.onchange=function(){updatePlan();};
  loadLayout();
  bootModeLoad();
  e=$('bmApply');if(e)e.onclick=doBootModeSwitch;
  e=$('sysRamBootFile');if(e)e.onchange=function(){var g=$('sysRamBootGo');if(g)g.disabled=!this.files[0];};
  e=$('sysRamBootGo');if(e)e.onclick=doRamBoot;
  e=$('upgrade');if(e)e.onclick=doBwUpdate;
  e=$('upgfile');if(e)e.onchange=probeBwImg;
  e=$('restoreOem');if(e)e.onclick=doRestoreOem;
  e=$('restoreBootOem');if(e)e.onclick=doRestoreBootOem;
  e=$('uninstallBw');if(e)e.onclick=doRestoreOem;
  e=$('syzygyRestoreBtn');if(e)e.onclick=doSyzygyRestore;
  var desc=$('sysFullDesc');if(desc)desc.textContent='按包内 DTB 分区表自动识别写入位置；识别不出分区表一律拒绝写入。上传后先检测，确认后再写入。';
  var upgNote=$('upgNote');if(upgNote)upgNote.textContent='上传 bootweb-g7615.uImage（4 KiB ~ 256 KiB），仅替换 mtd1 blk14–19 的 bootweb 镜像，不改 bootcmd/引导链。';
  var cardHint=$('cardHint');if(cardHint)cardHint.innerHTML='每分区一张卡片：点「下载备份」保存原厂分区；除 <b>mtd1 u-boot</b>（含 BTL 与 U-Boot 代码）始终只读外，其余分区均可直接上传镜像写回（含原厂参数/校准/kernel1，写前请确认用途）。擦除块 128 KiB，起始/大小逐行对应原厂 <code>/proc/mtd</code>。mtd12 rootfs1 / mtd13 rootfs2 是内核从 UBI 卷虚拟的块设备，无独立 Flash 区域，不备份。U-Boot env 位于 <b>mtd1 u-boot</b> 尾部 <code>0x280000</code>（块 20–23，每块 128 KiB）；读写 env 请用「bootweb 与 env」面板。';
  wireEnvTools();
  renderPartNav();renderCards();switchView('vSys');loadInfo();
}
init();
