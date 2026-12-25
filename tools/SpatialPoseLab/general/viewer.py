"""Write the local, dependency-free side-by-side measurement inspector."""

from frames import SAMPLES
from measure import OUT, report
import json
import numpy as np

LABELS = {
    "fixed": "固定 74°",
    "hud": "预览版 · 读仪表",
    "travel": "仅速度先验",
    "geometry": "直接拟合视场角",
    "visual": "视觉估焦",
    "guarded": "视觉估焦＋速度先验",
    "bridge-travel": "速度先验＋大范围匹配",
    "bridge-visual": "视觉估焦＋大范围匹配",
    "bridge-guarded": "视觉估焦＋速度先验＋大范围匹配",
    "masked": "遮挡 · 固定 74°",
    "mask-bridge-visual": "遮挡 · 视觉估焦＋大范围匹配",
    "mask-bridge-guarded": "遮挡 · 视觉估焦＋速度先验＋大范围匹配",
}


def build():
    samples = {}
    methods = {}
    for tag, label in LABELS.items():
        rows = report(tag)
        assert len(rows) == 249
        e = np.array([r[-1] for r in rows])
        v = e[np.isfinite(e)]
        methods[tag] = [label, len(v), round(np.median(v)), round(np.percentile(v, 90)), int(sum(v < 100))]
        lookup = {(r[1], r[3]): r for r in rows}
        for k, secs in SAMPLES.items():
            for t in secs:
                frame = round(t * 60)
                name = f"{k}{frame}"
                if not (OUT / "views" / f"{name}.jpg").is_file():
                    raise FileNotFoundError(name)
                r = lookup[k, frame]
                sample = samples.setdefault(name, dict(k=k, t=t, g=r[2], x=int(r[4]), y=int(r[5]), pred={}))
                sample["pred"][tag] = [
                    round(float(n), 1) if np.isfinite(n) and n != -999 else None for n in r[6:]
                ]
    data = json.dumps([samples, methods], ensure_ascii=False, allow_nan=False)
    (OUT / "index.html").write_text(HTML.replace("__DATA__", data), encoding="utf8")


HTML = r"""<!doctype html>
<html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>空间锚点 · 无仪表实验</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#101419;color:#ecf2f4;font:15px/1.55 "Segoe UI","Microsoft YaHei",sans-serif;font-variant-numeric:tabular-nums}
main{max-width:1190px;padding:22px 30px;margin:auto}h1{font-size:25px;margin:0 0 5px;letter-spacing:1px}h2{margin:20px 0 10px;font-size:18px}
#info,p,small{color:#afbdc9;margin:5px 0 10px}small{font-size:13px}button,select{background:#1d2730;color:#d9e1ec;border:1px solid #384854;font:inherit;border-radius:6px;cursor:pointer;padding:4px 10px}
button:hover,select:hover{border-color:#8dc7e1}button[aria-pressed=true]{background:#b8ede7;color:#102529;border-color:#b8ede7;font-weight:bold}
header,.controls,.tools,#ticks,.line{display:flex;align-items:center;gap:8px;flex-wrap:wrap}header,.line{justify-content:space-between}
.controls{margin:14px 0}.controls>div{flex:1;min-width:285px}select{width:100%;margin-bottom:4px}.red{color:#ff9389}.green{color:#69efd7}
#stage{position:relative;background:#090b10;aspect-ratio:16/9}#photo,svg{display:block;position:absolute;width:100%;height:100%}
#stage:after{content:"";position:absolute;bottom:0;width:100%;height:3%;background:#101419}
#note{padding:10px 14px;background:#1a2630;border-left:3px solid #70decd;margin:6px 0 12px}
#ticks{gap:5px;font-size:14px}#ticks span{min-width:90px;color:#9fb1c1}
table{border-collapse:collapse;width:100%;text-align:right}td,th{border-bottom:1px solid #2b343d;padding:7px 10px}th{color:#a3b5c0;font-weight:400}td:first-child,th:first-child{text-align:left}tr.chosen{background:#162e2e;color:#86f2df}tr.ref{background:#342629;color:#ffada7}
@media(max-width:700px){main{padding:12px}table{font-size:12px}td,th{padding:6px 3px}h1{font-size:21px}}
</style>
<main><header><h1>空间锚点 · 无仪表实验</h1><div class="tools"><button id="prev" aria-label="上一帧">←</button><strong id="cur"></strong><button id="next" aria-label="下一帧">→</button></div></header>
<div id="info">5 段录像 · 249 个标注时刻 · 24 帧可查看　|　误差按 2560 × 1440 原画计算</div>
<div class="tools"><select id="clip" aria-label="录像" style="width:auto"></select><div id="ticks"></div></div>
<div class="controls"><div class="red"><select id="base" aria-label="对照方案"></select><div id="ra"></div></div>
<div class="green"><select id="test" aria-label="实验方案"></select><div id="rb"></div></div></div>
<div class="line"><strong id="scene"></strong><label><input id="visible" type="checkbox" checked> 叠加标记　○ 人工中心</label></div>
<div id="stage"><img id="photo" alt="选中时刻的原始游戏画面"><svg viewBox="0 0 2560 1440" fill="none" id="layer"></svg></div>
<div id="note"></div>
<small>图中的原有图标来自录像。红叉和绿框是重算结果。遮挡组仅在算法输入上盖住仪表两侧，背景仍展示原画。可用左右键切换样本。</small>
<h2>全部标注的重投影误差</h2>
<table><thead><tr><th>方案</th><th>可投影</th><th>中位数</th><th>P90</th><th>小于 100 px</th></tr></thead><tbody id="scores"></tbody></table>
<p>分母为 249，未投影的时刻不参与距离分位数，计入小于 100 像素的命中率分母。两种估焦方案都使用游戏坐标、小地图朝向和画面运动。带速度先验的方案另用已有镜头档位。遮挡也会移除地物。</p>
<p>同一批录像参与了参数选择。时间点相关，地图点与人工中心均有误差。结果用于比较方法，不能直接推算全体玩家的体验。</p></main>
<script>
const [samples,methods]=__DATA__, ids=Object.keys(samples), $=id=>document.getElementById(id)
const clips={N:"02:26:36 · 雨夜",M:"10:29:35 · 草坡",Q:"00:05:07 · 飞行与步行",C:"23:35:52 · 混合移动",B:"22:50:25 · 飞行"}
const groups={field:"雨夜近处目标",far:"雨夜远处目标",slope:"草坡目标",flight:"飞行",ground:"地面"}
const captions={
 N13560:"急速下压时常规光流漏掉了大段旋转。大范围匹配找回部分俯角，此帧读取仪表仍更准。",
 N15960:"第二次快速下压仍有约 200 像素的残差。这里缺少可靠的绝对俯角参考。",
 M15444:"预览版在草坡给出了约 −46° 的仪表俯角。选择读仪表方案与固定视场角对照，能分离误读和匹配算法的影响。",
 M17580:"这是草坡中原预览版误差更小的一帧。关掉仪表也有代价。",
 Q4680:"这段前飞依赖视场角选择。切换到无速度先验的方案，可看到直飞时视觉估焦的局限。",
 Q4770:"接近画面边缘时，不同视场角会改变能否投影。无点也计入总分母。",
 C6540:"各种方案都存在约 252 像素的偏差。当前证据无法把这帧归因于仪表。"
}
let index=0
function clock(s){return Math.floor(s/60).toString().padStart(2,'0')+':'+(s%60).toFixed(1).padStart(4,'0')}
for(const [k,v] of Object.entries(clips))$('clip').add(new Option(v,k))
for(const id of ['base','test'])for(const [k,v] of Object.entries(methods))$(id).add(new Option(v[0],k))
$('base').value='fixed';$('test').value='bridge-guarded'
function show(j){
 index=(j+ids.length)%ids.length
 const id=ids[index],s=samples[id],a=$('base').value,b=$('test').value
 $('cur').textContent=(index+1)+' / '+ids.length
 $('photo').src='views/'+id+'.jpg'
 $('clip').value=s.k
 $('scene').textContent=clock(s.t)+'　'+groups[s.g]
 $('ticks').replaceChildren()
 ids.forEach((k,i)=>{if(samples[k].k!==s.k)return
  let btn=document.createElement('button');btn.textContent=clock(samples[k].t)
  btn.setAttribute('aria-pressed',i===index);btn.onclick=()=>show(i);$('ticks').append(btn)})
 const ring='<circle cx="'+s.x+'" cy="'+s.y+'" r="38"/>'
 function mark(key,target,symbol,color){
  const [x,y,p,f,e]=s.pred[key]
  $(target).textContent=symbol+' '+(e===null?'未投影':e.toFixed(1)+' px')+'　俯仰 '+(p===null?'未知':p.toFixed(1)+'°')+'　视场 '+f.toFixed(1)+'°'
  if(e===null)return ''
  const shape=symbol==='×'?'<path d="M-20 -20L20 20M20 -20L-20 20"/>':'<rect x="-27" y="-27" width="54" height="54"/>'
  return '<path stroke="'+color+'" stroke-width="3" stroke-dasharray="9 7" d="M'+s.x+' '+s.y+'L'+x+' '+y+'"/><g transform="translate('+x+' '+y+')">'+outline(shape,color)+'</g>'
 }
 function outline(shape,c){return '<g stroke="#10141c" stroke-width="11">'+shape+'</g><g stroke="'+c+'" stroke-width="6">'+shape+'</g>'}
 $('layer').innerHTML=outline(ring,'white')+mark(a,'ra','×','#ff675e')+mark(b,'rb','□','#36ffda')
 $('layer').style.opacity=$('visible').checked?1:0
 $('note').textContent=captions[id]??({ground:'这里使用完整片段连续估计。步行冷启动实验另行清空了全部历史。',slope:'切换到读仪表的预览版，可以检查草坡上的误读。',flight:'比较视觉估焦与速度先验，观察前飞时的视场角和出屏情况。'}[s.g]??'对照同一时刻的投影误差，注意大范围匹配仍可能残留俯角漂移。')
 $('scores').innerHTML=Object.entries(methods).map(([k,[name,n,m,p,hit]])=>'<tr class="'+(k===b?'chosen':k===a?'ref':'')+'"><td>'+name+'</td><td>'+n+'</td><td>'+m+'</td><td>'+p+'</td><td>'+hit+'</td></tr>').join('')
}
$('clip').onchange=()=>show(ids.findIndex(k=>samples[k].k===$('clip').value))
$('prev').onclick=()=>show(index-1);$('next').onclick=()=>show(index+1)
for(let id of ['base','test','visible'])$(id).onchange=()=>show(index)
document.addEventListener('keydown',e=>{if(e.target.tagName==='SELECT')return
 if(e.key==='ArrowLeft'||e.key==='ArrowRight'){e.preventDefault();show(index+(e.key==='ArrowLeft'?-1:1))}})
show(0)
</script></html>"""
if __name__ == "__main__":
    build()
