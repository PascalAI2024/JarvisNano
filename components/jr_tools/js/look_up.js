// Two independent searches; a dead upstream must not strand the other result.
const q=__QUESTION__;
const day=new Date().toLocaleDateString("en-US",{timeZone:"America/New_York",weekday:"long",year:"numeric",month:"long",day:"numeric"});
const clean=(x,n)=>String(x||"").replace(/[#*_`>|]+/g,"").replace(/\s+/g," ").trim().slice(0,n).replace(/[\uD800-\uDBFF]$/,"");
let timer;
const timeout=new Promise(resolve=>{timer=setTimeout(()=>resolve([]),8000)});
const search=async text=>{
    try {
        const r=await jarvis.websearch(text);
        return Array.isArray(r?.results)?r.results:[];
    } catch (_) {return []}
};
let plain,dated;
try {
    [plain,dated]=await Promise.all([Promise.race([search(q),timeout]),Promise.race([search(q+" "+day.replace(/^\w+, /,"")),timeout])]);
} finally {clearTimeout(timer)}
const seen=new Set(),results=[];
for(let i=0;i<8 && results.length<7;i++)for(const list of [plain,dated]){
    const h=list[i],key=h&&(h.link||h.title);
    if(!key||seen.has(key)||results.length===7)continue;
    const text=clean(h.snippet,300);
    if(!text)continue;
    seen.add(key);
    results.push({title:clean(h.title,70),text,date:clean(h.date,14)});
}
if(!results.length)return {error:"nothing found; say so, do not guess"};
const body={today:day,results},encoder=new TextEncoder();
while(encoder.encode(JSON.stringify(body)).length>__BUDGET__)results.pop();
return body;
