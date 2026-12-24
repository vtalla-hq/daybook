// A second implementation of the jump study, written from HYPOTHESES.md by the reviewer. No code shared with src/.
// Usage: independent_check DIR OUTDIR END_MIN MULT SYMBOL...   (DIR holds SYMBOL.itch files from tools/split; MULT = threshold in average spreads)
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>
using namespace std; using u64=uint64_t; using i64=int64_t;
static u64 be(const unsigned char*p,int n){u64 x=0;while(n--)x=x<<8|*p++;return x;}
struct O{char side;i64 px;i64 sh;u64 born;}; struct Q{u64 t;i64 m2;i64 spr;}; struct X{u64 t;char side;i64 px,sh;u64 born;};
int main(int c,char**v){ string dir=v[1],od=v[2]; const u64 S=1000000000ull,MS=1000000; u64 END=atoll(v[3])*60*S; double mult=atof(v[4]);
 FILE*fj=fopen((od+"/jumps.csv").c_str(),"w"),*fm=fopen((od+"/moves.csv").c_str(),"w");
 fprintf(fj,"symbol,onset,trigger,dir,v,sh0,loss0,early_sh,early_loss,loss50,loss1ms,sh1s,loss1s,prior10,prior100,early_after_move,mid,bp\n");
 fprintf(fm,"symbol,block,isjump,n,sh_all,loss_0,loss_50_1ms,sh_50_1ms\n");
 for(int a=5;a<c;a++){ FILE*f=fopen((dir+"/"+v[a]+".itch").c_str(),"rb"); fseek(f,0,SEEK_END); size_t N=ftell(f); rewind(f); vector<unsigned char> d(N); if(fread(d.data(),1,N,f)!=N) return 1; fclose(f);
  unordered_map<u64,O> ord; ord.reserve(1<<20); map<i64,i64> bid,ask; vector<Q> q; vector<X> ex; bool mkt=false,trad=false,opened=false;
  auto cut=[&](O&o,i64 n){auto&b=o.side=='B'?bid:ask;auto it=b.find(o.px);if((it->second-=n)==0)b.erase(it);o.sh-=n;};
  auto put=[&](u64 r,O o){ord[r]=o;(o.side=='B'?bid:ask)[o.px]+=o.sh;};
  for(size_t i=0;i+2<=N;){ size_t L=be(&d[i],2); const unsigned char*m=&d[i+2]; i+=2+L; char ty=m[0]; u64 t=be(m+5,6);
   if(ty=='S'){ if(m[11]=='Q')mkt=true; if(m[11]=='M')mkt=false; }
   else if(ty=='H') trad=m[19]=='T';
   else if(ty=='Q'){ if(m[39]=='O'||m[39]=='H')opened=true; }
   else if(ty=='A'||ty=='F') put(be(m+11,8),{(char)m[19],(i64)be(m+32,4),(i64)be(m+20,4),t});
   else if(ty=='E'||ty=='C'){ O&o=ord.at(be(m+11,8)); i64 n=be(m+19,4),px=o.px; bool ok=true; if(ty=='C'){ok=m[31]=='Y';px=be(m+32,4);} if(ok)ex.push_back({t,o.side,px,n,o.born}); cut(o,n); if(!o.sh)ord.erase(be(m+11,8)); }
   else if(ty=='X'){ O&o=ord.at(be(m+11,8)); cut(o,be(m+19,4)); if(!o.sh)ord.erase(be(m+11,8)); }
   else if(ty=='D'){ O&o=ord.at(be(m+11,8)); cut(o,o.sh); ord.erase(be(m+11,8)); }
   else if(ty=='U'){ u64 r=be(m+11,8); O o=ord.at(r); cut(o,o.sh); ord.erase(r); put(be(m+19,8),{o.side,(i64)be(m+31,4),(i64)be(m+27,4),t}); }
   Q x{t,0,0}; if(mkt&&trad&&opened&&!bid.empty()&&!ask.empty()){ i64 b=bid.rbegin()->first,k=ask.begin()->first; if(b<k)x={t,b+k,k-b}; }
   if(q.empty()?x.m2!=0:(x.m2!=q.back().m2||x.spr!=q.back().spr)) q.push_back(x); }
  auto at=[&](u64 t){auto it=upper_bound(q.begin(),q.end(),t,[](u64 x,const Q&y){return x<y.t;});return it==q.begin()?(i64)0:prev(it)->m2;};
  const u64 A=(9*60+45)*60*S,B=600*60*S; double w=0,wt=0; for(size_t i=0;i<q.size();i++){u64 s=max(q[i].t,A),e=min(i+1<q.size()?q[i+1].t:B,B); if(e>s&&q[i].m2){w+=(double)q[i].spr*(e-s);wt+=e-s;}} if(!wt)continue;
  i64 thr=max<i64>(200,(i64)ceil(mult*w/wt)); vector<Q> mv; for(auto&x:q) if(mv.empty()||x.m2!=mv.back().m2) mv.push_back(x);
  auto first=[&](u64 t){return lower_bound(ex.begin(),ex.end(),t,[](const X&x,u64 y){return x.t<y;});};
  // jumps: brute force over mid changes
  struct J{u64 on,tr;int d;size_t k;}; vector<J> js; u64 last=0; size_t lo=0;
  for(size_t i=1;i<mv.size();i++){ if(mv[i].t>=END)break; if(!mv[i].m2||mv[i].t<B)continue; while(lo<i&&mv[lo+1].t+10*MS<=mv[i].t)lo++; 
   size_t L=i,H=i; for(size_t j=i;j-->lo;){ if(!mv[j].m2)break; if(L==i||mv[j].m2<mv[L].m2)L=j; if(H==i||mv[j].m2>mv[H].m2)H=j; } if(L==i)continue;
   i64 up=mv[i].m2-mv[L].m2,dn=mv[H].m2-mv[i].m2; if(max(up,dn)<2*thr)continue; int dd=up>=dn?1:-1; size_t k=(dd>0?L:H)+1; if(mv[k].t<B||(last&&mv[k].t<=last+S+10*MS))continue; js.push_back({mv[k].t,mv[i].t,dd,k}); last=mv[i].t; }
  for(auto&j:js){ i64 V=at(j.on+S); if(!V)continue; double s0=0,l0=0,es=0,el=0,l50=0,l1=0,s1s=0,l1s=0,eam=0; char side=j.d>0?'S':'B';
   u64 p10=0; bool p100=false; for(size_t k=j.k;k-->0&&mv[k].t+100*MS>=j.on;){ if(mv[k].t<j.on){p100=true; if(mv[k].t+10*MS>=j.on)p10=mv[k].t;} }
   for(auto it=first(j.on-10*MS);it!=ex.end()&&it->t<=j.on+S;++it){ if(it->side!=side||it->born>=j.on)continue; double l=j.d*(V/2.0-it->px)/1e4*it->sh; if(it->t<j.on){es+=it->sh;el+=l;if(p10&&it->t>p10)eam+=l;} if(it->t<=j.on){s0+=it->sh;l0+=l;} if(it->t<=j.on+50000)l50+=l; if(it->t<=j.on+MS)l1+=l; s1s+=it->sh;l1s+=l; }
   fprintf(fj,"%s,%llu,%llu,%d,%.5f,%.0f,%.4f,%.0f,%.4f,%.4f,%.4f,%.0f,%.4f,%d,%d,%.4f,%.4f,%.3f\n",v[a],(unsigned long long)j.on,(unsigned long long)j.tr,j.d,V/2e4,s0,l0,es,el,l50,l1,s1s,l1s,p10!=0,p100,eam,V/2e4,1e4*thr*2.0/V); }
  // every first move of the mid (none in the 10 ms before): what cancelling at 50us instead of 1ms saves, whether or not a jump follows
  map<pair<u64,int>,array<double,5>> g; size_t jp=0; for(size_t i=1;i<mv.size();i++){ if(mv[i].t<B||mv[i].t>=END||!mv[i].m2||!mv[i-1].m2)continue; if(mv[i-1].t+10*MS>=mv[i].t)continue; int dd=mv[i].m2>mv[i-1].m2?1:-1; u64 t=mv[i].t; i64 V=at(t+S); if(!V)continue; while(jp<js.size()&&js[jp].on<t)jp++; bool isj=jp<js.size()&&js[jp].on==t&&js[jp].d==dd; auto&r=g[{t/(300*S),isj}]; r[0]++; char side=dd>0?'S':'B';
    for(auto it=first(t);it!=ex.end()&&it->t<=t+MS;++it){ if(it->side!=side||it->born>=t)continue; double l=dd*(V/2.0-it->px)/1e4*it->sh; r[1]+=it->sh; if(it->t==t)r[2]+=l; if(it->t>t+50000){r[3]+=l;r[4]+=it->sh;} } }
  for(auto&[k,r]:g) fprintf(fm,"%s,%llu,%d,%.0f,%.0f,%.4f,%.4f,%.0f\n",v[a],(unsigned long long)k.first,k.second,r[0],r[1],r[2],r[3],r[4]);
 } }
