function $(id){return document.getElementById(id);}
function fmtSz(sz){return sz>=1048576?((sz%1048576===0?(sz/1048576):(sz/1048576).toFixed(1))+'M'):(Math.round(sz/1024)+'K');}
function setHidden(id,on){var e=$(id);if(!e)return;e.hidden=!!on;if(on)e.classList.add('hidden');else e.classList.remove('hidden');}
function logLine(msg){var e=$('logs');if(!e)return;e.hidden=false;var t=new Date().toTimeString().slice(0,8);e.textContent+='['+t+'] '+msg+'\n';e.scrollTop=e.scrollHeight;}
function getJSON(path){return fetch(path,{cache:'no-store'}).then(function(r){if(!r.ok)throw Error('HTTP '+r.status);return r.json();});}
function postJSON(path){return fetch(path,{method:'POST'}).then(function(r){return r.json().catch(function(){return {ok:false,msg:'HTTP '+r.status};});});}
function postText(path,text){return fetch(path,{method:'POST',headers:{'Content-Type':'text/plain; charset=utf-8'},body:text}).then(function(r){return r.json().catch(function(){return {ok:false,msg:'HTTP '+r.status};});});}
function postFile(path,file,onProgress){
  return new Promise(function(resolve,reject){
    var xhr=new XMLHttpRequest();xhr.open('POST',path,true);
    if(xhr.upload&&onProgress)xhr.upload.onprogress=function(e){if(e.lengthComputable)onProgress(e.loaded/e.total);};
    xhr.onload=function(){
      var j;try{j=JSON.parse(xhr.responseText);}catch(e){j={ok:false,msg:xhr.responseText.slice(0,200)};}
      if(xhr.status>=200&&xhr.status<300)resolve(j);else reject(j);
    };
    xhr.onerror=function(){reject({ok:false,msg:'传输中断，请检查网线连接'});};
    xhr.send(file);
  });
}
function setProgress(bar,ratio){if(bar)bar.value=Math.round(ratio*100);}
function busy(on){
  var ids=['boot','reboot','sysFullGo','sysClrGo','upgrade','restoreOem','restoreBootOem','uninstallBw'];
  for(var i=0;i<ids.length;i++){var e=$(ids[i]);if(e)e.disabled=on;}
  for(var el of document.querySelectorAll('.hx-restore-btn'))el.disabled=on;
}
