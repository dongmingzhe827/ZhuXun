"use strict";

// Tabler Gallery and Search Results layouts, using their original responsive
// grid, GalleryPhoto card, NavAside, modal, list-group and form components.
const el = id => document.getElementById(id);
const esc = value => String(value ?? "").replace(/[&<>"']/g,
  c => ({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]));
const ico = name => `<span data-icon="${name}" aria-hidden="true"><span class="icon" style="--symbol:url('/vendor/outline/${name}.svg')"></span></span>`;
document.querySelectorAll("[data-icon]").forEach(node => {
  if (!node.className) node.outerHTML=ico(node.dataset.icon);
  else node.innerHTML=ico(node.dataset.icon);
});
const page = {
  query:"", photo:null, preview:"", place:null, radius:2, gps:true, gallery:true,
  data:null, current:null, busy:false, scroll:0
};
const placeModal = tabler.Modal.getOrCreateInstance(el("place-dialog"));
const photoModal = tabler.Modal.getOrCreateInstance(el("photo-dialog"));
const finite = n => typeof n === "number" && Number.isFinite(n);
const dist = n => !finite(n) || n < 0 ? "" : n<1 ? Math.round(n*1000)+" 米" : String(+n.toFixed(2))+" 公里";
const cover = path => typeof path === "string" && path.startsWith("/data/photos/") ? esc(path) : "";
const busy = msg => `<div class="d-flex align-items-center gap-2 p-3" role="status"><span class="spinner-border spinner-border-sm text-primary"></span>${esc(msg)}</div>`;
const banner = msg => `<div class="alert alert-warning" role="alert">${esc(msg)}</div>`;
const locationLabel = item => [item.city,item.type].filter(Boolean).map(esc).join(" · ");
const href = id => "#place/" + Number(id);

function sourceLink(name, url) {
  if (!/^https?:\/\/[^\s]+$/i.test(url || "")) return esc(name);
  return `<a href="${esc(url)}" target="_blank" rel="noopener noreferrer">${esc(name || "查阅原文")} ${ico("external-link")}</a>`;
}

async function getApi(action, params={}, photo=null) {
  const query = new URLSearchParams(params);
  const request = photo ? {method:"POST",headers:{"Content-Type":photo.type || "application/octet-stream"},body:photo} : {};
  const res = await fetch("/api/"+action+"?"+query,request);
  const json = await res.json();
  if (!res.ok || json.error) throw new Error(json.error || "未能读取资料，请稍后重试。");
  return json;
}

// A request holds a single UI lock. Browser history remains usable; a changed
// hash schedules a refresh when the current model invocation has completed.
let pendingNavigation=false;
async function single(operation) {
  if(page.busy)return;
  page.busy=true;
  document.querySelectorAll("button:not(.btn-close),input,select").forEach(n=>{
    if(!n.disabled){n.disabled=true;n.setAttribute("data-wait","");}
  });
  try {await operation();}
  finally {
    page.busy=false;
    document.querySelectorAll("[data-wait]").forEach(n=>{n.disabled=false;n.removeAttribute("data-wait");});
    if(pendingNavigation){pendingNavigation=false;route();}
  }
}

function linksView(items) {
  return items.map(it=>`<a href="${href(it.id)}" class="list-group-item list-group-item-action">
    <div class="d-flex align-items-center gap-3">
      ${cover(it.cover) ? `<img class="rec-thumb rounded" src="${cover(it.cover)}" alt="">` : ""}
      <div class="flex-fill">
        <div class="fw-semibold">${esc(it.name)} ${dist(it.km) ? `<span class="text-secondary fw-normal ms-1">${dist(it.km)}</span>`:""}</div>
        <div class="small text-secondary mt-1">${esc(it.reason || it.type)}</div>
      </div>
      ${ico("chevron-right")}
    </div></a>`).join("");
}

// Adapted from Tabler's GalleryPhoto.astro. The author and popularity slots
// are replaced by the city/type and distance or image similarity.
function galleryCard(it,idx) {
  const score=page.photo && finite(it.cosine) && cover(it.cover) ? "相似度 "+it.cosine.toFixed(3) : "";
  const label=page.photo && idx===0 ? "首位候选" : "";
  const columns = page.photo ? "col-sm-6 col-lg-4" : "col-sm-6 col-lg-4 col-xl-3";
  return `<div class="${columns}">
    <div class="card card-sm">
      <a href="${href(it.id)}" class="d-block" tabindex="-1" aria-hidden="true">
        <img src="${cover(it.cover)}" class="card-img-top" alt="${esc(it.name)}">
      </a>
      <div class="card-body">
        <div class="d-flex align-items-center">
          <div>
            <div class="card-title mb-1"><a href="${href(it.id)}" class="stretched-link text-reset">${esc(it.name)}</a></div>
            <div class="text-secondary">${locationLabel(it)}</div>
          </div>
          <div class="ms-auto text-end text-secondary">
            ${label ? `<div class="small text-primary">${label}</div>`:""}
            ${score ? `<div class="small">${score}</div>`:""}
            ${dist(it.km) ? `<div>${dist(it.km)}</div>`:""}
            ${!label && !score && !dist(it.km) ? ico("chevron-right") : ""}
          </div>
        </div>
      </div>
    </div>
  </div>`;
}

function recordRow(it){
  return `<a href="${href(it.id)}" class="list-group-item list-group-item-action">
    <div class="d-flex gap-3 align-items-center">
      ${cover(it.cover) ? `<img class="rounded" src="${cover(it.cover)}" alt="" width="76" height="48" style="object-fit:cover">`:ico("book-2")}
      <div class="flex-fill">
        <div class="fw-semibold">${esc(it.name)}</div>
        <div class="text-secondary mt-1">${locationLabel(it)}</div>
      </div>
      <span class="text-secondary">${dist(it.km)}</span>${ico("chevron-right")}
    </div>
    </a>`;
}

function renderBrowse(){
  const data=page.data || {items:[]};
  const entries=data.items || [];
  const filtered=page.gallery ? entries.filter(it=>cover(it.cover)) : entries;
  const gpsOrigin=data.origin && !page.place;
  const near=!!(page.place || gpsOrigin);
  const hasSearch=!!(page.query || page.photo || near);
  el("title").textContent=page.photo?"相似建筑":page.query?"搜索结果":near?"附近建筑":page.gallery?"建筑图集":"全部档案";
  el("count").textContent=filtered.length+" 条"+(near?" · "+dist(page.radius)+"内":"");
  el("where").textContent=page.place ? (page.place.label || "已指定位置")+" · "+dist(page.radius) :
    gpsOrigin ? "照片 GPS · "+dist(page.radius) : "位置筛选";
  el("place-clear").hidden=!near;
  for(const [id,on] of [["photos",page.gallery],["all",!page.gallery]]){
    el(id).classList.toggle("active",on);
    el(id).setAttribute("aria-pressed",String(on));
  }
  el("notice").innerHTML=(data.notice?banner(data.notice):"")+
    (hasSearch ? `<div class="mb-3 d-flex flex-wrap align-items-center gap-2">
      ${page.query?`<span class="text-secondary">关键词「${esc(page.query)}」</span>`:""}
      ${data.origin && finite(data.origin.lat) && finite(data.origin.lon)?`<span class="text-secondary">${esc(data.origin.source)} · ${data.origin.lat.toFixed(5)}, ${data.origin.lon.toFixed(5)}</span>`:""}
      <button class="btn btn-link btn-sm ms-auto" type="button" id="reset-query">重置筛选</button></div>`:"");
  if(el("reset-query"))el("reset-query").onclick=reset;
  el("image-aside").hidden=!page.photo;
  el("result-column").className=page.photo?"col-md-9":"col-12";
  if(page.photo){
    const tags=(data.tags || []).filter(t=>t.label);
    el("image-aside").innerHTML=`<div class="card card-sm">
      <img src="${esc(page.preview)}" class="card-img-top" alt="待识别照片">
      <div class="card-body">
        <div class="fw-semibold">照片特征</div>
        <div class="text-secondary mt-1">${tags.map(t=>esc(t.label)).join("、") || "暂未提取出明确特征"}</div>
        <button type="button" id="discard-photo" class="btn btn-sm mt-2">${ico("x")}移除照片</button>
      </div>
    </div>
    <div class="small text-secondary mt-2">以图片相似度提供候选，请对照原图和文献确认。相似度不代表识别概率。</div>`;
    el("discard-photo").onclick=()=>{discardPhoto();search();};
  } else el("image-aside").replaceChildren();
  el("gallery").innerHTML=filtered.length ? (page.gallery ? filtered.map(galleryCard).join("") :
    `<div class="col-12"><div class="card"><div class="list-group list-group-flush">${filtered.map(recordRow).join("")}</div></div></div>`)
    : `<div class="col-12"><div class="empty">
        <p class="empty-title">${entries.length?"当前结果只有文字档案":"没有匹配的建筑"}</p>
        <p class="empty-subtitle text-secondary">${entries.length?"切换到全部档案即可查阅。":"请改用其他关键词或扩大位置范围。"}</p>
        <div class="empty-action"><button class="btn" id="loosen">${entries.length?"查看全部档案":"重置筛选"}</button></div>
      </div></div>`;
  if(el("loosen"))el("loosen").onclick=entries.length ? ()=>el("all").click() : reset;
}

function showList(){
  el("browse").hidden=false;
  el("detail").hidden=true;
  page.current=null;
  document.title="筑寻 · 乡土建筑导览";
}
async function search(){
  if(page.busy)return;
  if(location.hash)history.replaceState(null,"",location.pathname);
  showList();
  page.query=el("query").value.trim();
  const args={q:page.query,radius:page.radius,gps:page.gps?1:0};
  if(page.place){args.lat=page.place.lat;args.lon=page.place.lon;}
  el("feedback").innerHTML=busy(page.photo?"正在比对照片与建筑资料…":"正在检索…");
  el("results").hidden=true;
  el("notice").replaceChildren();
  await single(async()=>{
    try{
      page.data=await getApi("search",args,page.photo);
      renderBrowse();
      el("feedback").replaceChildren();
    }catch(e){
      page.data=null;
      renderBrowse();
      el("feedback").innerHTML=banner(e.message);
      el("gallery").replaceChildren();
    }finally{el("results").hidden=false;}
  });
}

function discardPhoto(){
  if(page.preview)URL.revokeObjectURL(page.preview);
  page.photo=null;page.preview="";
}
function reset(){
  if(page.busy)return;
  discardPhoto();
  page.place=null;page.radius=2;page.gallery=true;
  el("query").value="";
  search();
  window.scrollTo(0,0);
}
function newPhoto(file){
  if(!file || page.busy)return;
  if(file.size>32*1024*1024 || !file.size){
    el("camera-status").textContent="请选择不超过 32 MiB 的有效图片。";return;
  }
  page.gps=el("photo-gps").checked;
  el("gps").checked=page.gps;
  photoModal.hide();stopCamera();
  discardPhoto();
  page.photo=file;
  page.preview=URL.createObjectURL(file);
  page.gallery=true;
  el("query").value="";
  search();window.scrollTo(0,0);
}
el("search").onsubmit=e=>{
  e.preventDefault();
  if(!page.photo && el("query").value.trim())page.gallery=false;
  search();
};
el("photos").onclick=()=>{page.gallery=true;renderBrowse();};
el("all").onclick=()=>{page.gallery=false;renderBrowse();};
el("brand").onclick=e=>{e.preventDefault();reset();};
el("gps").onchange=()=>{
  page.gps=el("gps").checked;
  if(page.photo)search();
};
el("sample").onclick=async()=>{
  if(page.busy)return;
  el("sample").disabled=true;
  try{
    const response=await fetch("/data/photos/3.jpg");
    if(!response.ok)throw new Error("未找到示例图片。");
    const blob=await response.blob();
    if(page.busy)return;
    el("photo-gps").checked=page.gps;
    page.place=null;
    newPhoto(blob);
  }catch(e){
    if(page.current)el("article").insertAdjacentHTML("afterbegin",banner(e.message));
    else el("feedback").innerHTML=banner(e.message);
  }finally{el("sample").disabled=false;}
};

// Use the browser camera when possible. On mobile, the native camera chooser
// provides the original JPEG and can preserve optional EXIF location tags.
let camera=null,photoOpen=false;
const mobile=matchMedia("(pointer:coarse)").matches;
function stopCamera(){
  if(camera)camera.getTracks().forEach(t=>t.stop());
  camera=null;
  el("live").srcObject=null;
  el("live").hidden=true;
  el("camera-text").textContent=mobile?"拍照":"开启相机";
}
el("photo-dialog").addEventListener("show.bs.modal",()=>{
  photoOpen=true;stopCamera();
  el("photo-gps").checked=page.gps;
  el("camera-status").textContent="";
});
el("photo-dialog").addEventListener("hide.bs.modal",()=>{photoOpen=false;stopCamera();});
el("pick").onclick=()=>el("image-file").click();
for(const id of ["image-file","mobile-camera"])el(id).onchange=()=>{
  const file=el(id).files[0];
  el(id).value="";
  newPhoto(file);
};
el("shoot").onclick=async()=>{
  if(mobile){el("mobile-camera").click();return;}
  if(camera){
    const live=el("live");
    if(!live.videoWidth)return;
    const canvas=document.createElement("canvas");
    canvas.width=live.videoWidth;canvas.height=live.videoHeight;
    canvas.getContext("2d").drawImage(live,0,0);
    canvas.toBlob(file=>{if(photoOpen)newPhoto(file);},"image/jpeg",.95);
    return;
  }
  el("shoot").disabled=true;
  try{
    const stream=await navigator.mediaDevices.getUserMedia({video:{facingMode:{ideal:"environment"}},audio:false});
    if(!photoOpen){stream.getTracks().forEach(t=>t.stop());return;}
    camera=stream;el("live").srcObject=stream;el("live").hidden=false;
    el("camera-text").textContent="拍照并检索";
    el("camera-status").textContent="";
  }catch{
    el("camera-status").textContent="相机暂不可用，请允许浏览器使用相机，或直接选择照片。";
  }finally{el("shoot").disabled=false;}
};

let locLabel="",geoSequence=0;
function fillPlace(p){
  el("latitude").value=p?.lat ?? "";el("longitude").value=p?.lon ?? "";
  locLabel=p?.label || "";
}
el("place-dialog").addEventListener("show.bs.modal",()=>{
  fillPlace(page.place);
  el("radius").value=String(page.radius);
  el("place-status").textContent="可使用浏览器定位，也可直接输入十进制度数。";
});
el("place-dialog").addEventListener("hide.bs.modal",()=>{geoSequence++;});
for(const id of ["latitude","longitude"])el(id).oninput=()=>{geoSequence++;locLabel="手填位置";};
el("demo-location").onclick=()=>{
  geoSequence++;fillPlace({lat:25.8319906,lon:116.3531748,label:"长汀 · 惠吉门"});
  el("place-status").textContent="已填入惠吉门参考点，请选择半径后应用。";
};
el("my-location").onclick=()=>{
  const n=++geoSequence;
  function failed(){if(n===geoSequence)el("place-status").textContent="无法获取当前位置，请检查定位权限或手填坐标。";}
  if(!navigator.geolocation){failed();return;}
  el("place-status").textContent="正在请求位置权限…";
  navigator.geolocation.getCurrentPosition(pos=>{
    if(n!==geoSequence)return;
    fillPlace({lat:pos.coords.latitude,lon:pos.coords.longitude,label:"当前位置"});
    el("place-status").textContent="定位精度约 "+Math.round(pos.coords.accuracy)+" 米，请选择搜索半径。";
  },failed,{enableHighAccuracy:true,timeout:12000,maximumAge:30000});
};
el("place-form").onsubmit=e=>{
  e.preventDefault();
  const lat=el("latitude").valueAsNumber,lon=el("longitude").valueAsNumber;
  if(finite(lat)!==finite(lon)){
    el("place-status").textContent="请同时填写纬度和经度。";return;
  }
  page.place=finite(lat)?{lat,lon,label:locLabel || "手填位置"}:null;
  page.radius=Number(el("radius").value);
  if(!page.photo && page.place)page.gallery=false;
  placeModal.hide();search();
};
function removeLocation(){
  page.place=null;
  // Otherwise an embedded position would silently reapply the same filter.
  if(page.photo){page.gps=false;el("gps").checked=false;}
  placeModal.hide();
  search();
}
el("place-reset").onclick=removeLocation;
el("place-clear").onclick=removeLocation;

function factRows(facts) {
  return facts.map(f=>`<div class="list-group-item">
      <div class="fw-semibold mb-1">${esc(f.topic)}</div>
      <p class="mb-1">${esc(f.text)}</p>
      <div class="small text-secondary">${sourceLink(f.source,f.url)}</div>
    </div>`).join("");
}
function showDetail(data){
  const it=data.item, geo=finite(it.lat)&&finite(it.lon);
  const related=data.related || [],facts=data.facts || [];
  page.current=it.id;
  document.title=it.name+" · 筑寻";
  el("trail").textContent=[it.city,it.name].filter(Boolean).join(" / ");
  const starters=["建筑年代","建筑风格","文化背景","相关推荐"];
  const questions=["建于什么年代？","这座建筑是什么风格？","有什么文化背景？","附近还有哪些建筑推荐？"];
  el("article").innerHTML=`<div class="row row-cards">
    <article class="col-lg-7">
      <div class="card">
        ${cover(it.cover)?`<img class="card-img-top detail-photo" src="${cover(it.cover)}" alt="${esc(it.name)}">`:""}
        <div class="card-body">
          <div class="text-secondary mb-1">${locationLabel(it)}</div>
          <h1 class="mb-2">${esc(it.name)}</h1>
          ${it.description?`<p class="mb-2">${esc(it.description)}</p>`:""}
          ${it.location?`<p class="text-secondary mb-2">${esc(it.location)}</p>`:""}
          ${geo?`<div class="small text-secondary">${sourceLink(it.precision || "地标参考点",it.geoSource)} · ${it.lat.toFixed(5)}, ${it.lon.toFixed(5)}</div>`:""}
        </div>
        ${facts.length?`<div class="card-header"><h2 class="card-title">建筑资料与出处</h2></div>
        <div class="list-group list-group-flush">${factRows(facts)}</div>`:
        '<div class="card-footer text-secondary">这条档案缺少可靠的文献记录，具体年代与地点有待考证。</div>'}
      </div>
    </article>
    <aside class="col-lg-5">
      <div class="card mb-3">
        <div class="card-header"><h2 class="card-title">建筑问答</h2></div>
        <div class="card-body">
          <form id="ask-form">
            <div class="input-group">
              <input class="form-control" id="question" placeholder="想了解${esc(it.name)}的哪些故事？" maxlength="180" required aria-label="提问">
              <button type="submit" class="btn btn-primary" id="ask">提问</button>
            </div>
            <div class="d-flex flex-wrap gap-2 mt-3">
              ${starters.map((s,i)=>`<button type="button" class="btn btn-sm" data-ask="${i}">${s}</button>`).join("")}
            </div>
          </form>
          <div id="answer" aria-live="polite"></div>
        </div>
      </div>
      <div class="card">
        <div class="card-header"><h2 class="card-title">${geo?"附近建筑":"相关建筑"}</h2>
          ${geo?`<div class="ms-auto text-secondary">${dist(page.radius)}内</div>`:""}</div>
        ${related.length?`<div class="list-group list-group-flush">${linksView(related)}</div>`:
          `<div class="card-body text-secondary">${geo?"这个范围内暂时没有其他建筑记录。":"暂无资料充足的相似建筑。"}</div>`}
        ${geo?`<div class="card-footer py-2">
          <label class="d-flex align-items-center gap-2"><span class="text-nowrap">推荐半径</span>
            <select class="form-select form-select-sm" id="near-radius">${el("radius").innerHTML}</select>
          </label></div>`:""}
      </div>
    </aside>
    </div>`;
  el("ask-form").onsubmit=e=>{e.preventDefault();ask(it.id);};
  document.querySelectorAll("[data-ask]").forEach(button=>button.onclick=()=>{
    el("question").value=questions[Number(button.dataset.ask)];ask(it.id);
  });
  if(el("near-radius")){
    el("near-radius").value=String(page.radius);
    el("near-radius").onchange=()=>{
      page.radius=Number(el("near-radius").value);page.data=null;detail(it.id);
    };
  }
}

async function ask(id){
  const q=el("question").value.trim();
  if(!q||page.busy)return;
  el("answer").innerHTML=busy("正在查阅资料…");
  await single(async()=>{
    try{
      const data=await getApi("ask",{id,q,radius:page.radius});
      const mode={rag:"依据文献生成",evidence:"文献摘录",refused:"缺少可靠依据",recommend:"相关建筑"}[data.mode] || "回答";
      const related=data.mode==="recommend"?(data.related || []):[];
      el("answer").innerHTML=`<div class="border-top pt-3 mt-3">
        <div class="small text-secondary mb-1">${mode}</div>
        <p class="response mb-2">${esc(data.answer)}</p>
        ${(data.sources || []).map((s,i)=>`<div class="small mt-2">[${i+1}] ${sourceLink(s.source,s.url)}
          ${s.text?`<div class="text-secondary">${esc(s.text)}</div>`:""}</div>`).join("")}
        ${related.length?`<div class="list-group list-group-flush mt-2">${linksView(related)}</div>`:""}
      </div>`;
    }catch(e){el("answer").innerHTML=banner(e.message);}
  });
}
async function detail(id){
  if(page.busy){pendingNavigation=true;return;}
  if(!el("browse").hidden)page.scroll=window.scrollY;
  el("browse").hidden=true;el("detail").hidden=false;
  el("trail").textContent="";
  el("article").innerHTML=busy("正在查阅建筑资料…");
  window.scrollTo(0,0);
  await single(async()=>{
    try{showDetail(await getApi("detail",{id,radius:page.radius}));}
    catch(e){el("article").innerHTML=banner(e.message);}
  });
}
function route(){
  if(page.busy){pendingNavigation=true;return;}
  const match=location.hash.match(/^#place\/(\d+)$/);
  if(match){detail(Number(match[1]));return;}
  showList();
  if(page.data){renderBrowse();window.scrollTo(0,page.scroll);}
  else search();
}
window.addEventListener("hashchange",route);
route();
