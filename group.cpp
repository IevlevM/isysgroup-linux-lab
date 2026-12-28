#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Handle=SOCKET;
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/select.h>
using Handle=int;
#endif
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <vector>
#include <string>
#include <cstdint>
using namespace std;
using Timer=chrono::steady_clock;
using Moment=Timer::time_point;
long long elapsed(Moment a,Moment b){return chrono::duration_cast<chrono::nanoseconds>(b-a).count();}
int number(string t,int lo,int hi){
 size_t pos; int x=stoi(t,&pos);
 if(pos!=t.size()||x<lo||x>hi) throw runtime_error("invalid number: "+t);
 return x;
}
struct Record{
 uint32_t seq=0, received=0, confirmed=0;
 long long data=-1,calc=-1;
 Moment start;
 bool sent=false;
};
int main(int argc,char** argv) try {
 if(argc!=6) throw runtime_error("group hosts.txt ID seconds bytes output.csv");
#ifdef _WIN32
 WSADATA w; if(WSAStartup(MAKEWORD(2,2),&w))throw runtime_error("Winsock");
#endif
 ifstream cfg(argv[1]); vector<sockaddr_in> peers;
 string ip,port;
 while(cfg>>ip){
  if(!(cfg>>port))throw runtime_error("missing port");
  sockaddr_in a{};a.sin_family=AF_INET;a.sin_port=htons(number(port,1024,65535));
  if(inet_pton(AF_INET,ip.c_str(),&a.sin_addr)!=1)throw runtime_error("invalid address");
  for(auto b:peers)if(a.sin_port==b.sin_port&&a.sin_addr.s_addr==b.sin_addr.s_addr)throw runtime_error("duplicate endpoint");
  peers.push_back(a);
 }
 int n=int(peers.size());
 if(n<2||n>10)throw runtime_error("need 2..10 endpoints");
 int me=number(argv[2],0,n-1), seconds=number(argv[3],1,3600), bytes=number(argv[4],1024,51200);
 Handle sock=socket(AF_INET,SOCK_DGRAM,0);
 if(bind(sock,(sockaddr*)&peers[me],sizeof(sockaddr_in)))throw runtime_error("bind failed");
 // One shared multicast receive port. Each sender keeps its own source port.
 sockaddr_in group{}; group.sin_family=AF_INET; group.sin_port=htons(43880);
 inet_pton(AF_INET,"239.77.31.8",&group.sin_addr);
 Handle rx=socket(AF_INET,SOCK_DGRAM,0);
 auto opt=[](Handle h,int layer,int key,const auto& val){
  if(setsockopt(h,layer,key,reinterpret_cast<const char*>(&val),sizeof(val)))
   throw runtime_error("socket option failed: "+to_string(key));
 };
 int one=1,buffer=2*1024*1024;
 opt(rx,SOL_SOCKET,SO_REUSEADDR,one);
 opt(rx,SOL_SOCKET,SO_RCVBUF,buffer);
 sockaddr_in local=group; local.sin_addr.s_addr=htonl(INADDR_ANY);
 if(bind(rx,(sockaddr*)&local,sizeof(local)))throw runtime_error("group bind failed");
 ip_mreq membership{};membership.imr_multiaddr=group.sin_addr;
 membership.imr_interface=peers[me].sin_addr;
 opt(rx,IPPROTO_IP,IP_ADD_MEMBERSHIP,membership);
 opt(sock,IPPROTO_IP,IP_MULTICAST_IF,membership.imr_interface);
 int hops=(ntohl(peers[me].sin_addr.s_addr)>>24)==127?0:1;
 opt(sock,IPPROTO_IP,IP_MULTICAST_TTL,hops);
 opt(sock,IPPROTO_IP,IP_MULTICAST_LOOP,one);
 if(ifstream(argv[5]))throw runtime_error("choose a new CSV name");
 ofstream out(argv[5]);out.exceptions(ios::badbit|ios::failbit);
 out<<"round,received_mask,ack_mask,data_ns,work_ns,cycle_ns,ok,sum\n";
 // One slot per source. Only accepted slots contribute to the sum.
 vector<vector<unsigned char>> slots(n,vector<unsigned char>(bytes));
 fill(slots[me].begin(),slots[me].end(),me+1);
 vector<char> packet(65536),tx(bytes+8,char(me+1));
 auto send=[&](char kind,uint32_t seq){
  tx[0]='I';tx[1]='G';tx[2]=kind;tx[3]=char(me);
  for(int j=0;j<4;j++)tx[4+j]=char(seq>>(24-8*j));
  int len=kind=='D'?bytes+8:8;
  auto& destination=kind=='A'?peers[0]:group;
  if(sendto(sock,tx.data(),len,0,(sockaddr*)&destination,sizeof(sockaddr_in))!=len)throw runtime_error("send failed");
 };

 uint32_t required=((1u<<n)-1)^(1u<<me);
 Record r; uint32_t last=0,good=0,failed=0;
 uint64_t sum=0;
 auto finish=[&](bool ok){
  auto cycle=elapsed(r.start,Timer::now());
  if(ok)good++;else failed++;
  out<<r.seq<<','<<r.received<<','<<r.confirmed<<','<<r.data<<','<<r.calc<<','<<cycle<<','<<ok<<','<<(ok?sum:0)<<'\n';
  last=r.seq;r=Record{};
 };
 cout<<"READY "<<me<<" nodes="<<n<<" bytes="<<bytes<<endl;
 auto begin=Timer::now(),activity=begin;
 auto stop=begin+chrono::seconds(seconds);
 for(;;){
  auto now=Timer::now();
  if(!me&&!r.seq){
   if(now>=stop){for(int k=0;k<3;k++)send('X',last);break;}
   r.seq=last+1;r.start=now;r.sent=true;send('D',r.seq);
  }
  if(me&&now-activity>chrono::seconds(last?5:90))throw runtime_error("coordinator timeout");
  if(r.seq&&now-r.start>chrono::milliseconds(25)){finish(false);continue;}
  fd_set f;FD_ZERO(&f);FD_SET(rx,&f);if(!me)FD_SET(sock,&f);timeval tv{0,5000};
  int ready=select(int(std::max<Handle> (sock,rx))+1,&f,nullptr,nullptr,&tv);
  if(ready<0)throw runtime_error("select");
  if(!ready)continue;
  sockaddr_in src{};
#ifdef _WIN32
  int sl=sizeof(src);
#else
  socklen_t sl=sizeof(src);
#endif
  Handle input=FD_ISSET(rx,&f)?rx:sock;
  int len=recvfrom(input,packet.data(),int(packet.size()),0,(sockaddr*)&src,&sl);
  auto arrived=Timer::now();
#ifdef _WIN32
  if(len<0&&WSAGetLastError()==WSAECONNRESET)continue;
#endif
  if(len<0)throw runtime_error("receive");
  if(len<8||packet[0]!='I'||packet[1]!='G')continue;
  int i=(unsigned char)packet[3];char kind=packet[2];
  if((kind=='A')!=(input==sock))continue;
  if(i>=n||i==me||peers[i].sin_port!=src.sin_port||peers[i].sin_addr.s_addr!=src.sin_addr.s_addr)continue;
  uint32_t seq=0;
  for(int j=4;j<8;j++)seq=256*seq+(unsigned char)packet[j];
  if(me&&i==0&&kind=='X'&&len==8&&seq>=last){if(r.seq)finish(false);break;}
  if(seq<=last||seq<r.seq||(!me&&seq!=r.seq))continue;
  if(kind=='D'&&len==bytes+8){
   if(seq!=r.seq){
    if(r.seq)finish(false);
    r.seq=seq;r.start=arrived;
   }
   activity=arrived;
   if(r.received&(1u<<i))continue;
   copy(packet.begin()+8,packet.begin()+len,slots[i].begin());
   r.received|=1u<<i;
   if(me&&!i){send('D',seq);r.sent=true;}
  }else if(!me&&kind=='A'&&len==8)r.confirmed|=1u<<i;
  else continue;
  if(r.sent&&r.received==required&&r.data<0){
   auto t=Timer::now();r.data=elapsed(r.start,t);
   sum=0;
   for(auto& row:slots)sum=accumulate(row.begin(),row.end(),sum);
   r.calc=elapsed(t,Timer::now());
   if(sum!=uint64_t(bytes)*n*(n+1)/2){finish(false);continue;}
   if(me){send('A',seq);finish(true);continue;}
  }
  if(!me&&r.data>=0&&r.confirmed==required)finish(true);
 }
 out.close();
 cout<<"complete="<<good<<" incomplete="<<failed<<" elapsed_ms="<<elapsed(begin,Timer::now())/1000000<<endl;
 return good&& !failed?0:2;
}catch(const exception& e){cerr<<e.what()<<endl;return 1;}
