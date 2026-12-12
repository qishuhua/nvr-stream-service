#include "plan/timing.hpp"
#include "capture/frame_match.hpp"
#include <stdexcept>

static void check(bool pass) { if(!pass) throw std::runtime_error("timing regression"); }
int main(){
    using namespace hkmedia;
    using namespace hkmedia::plan;
    const auto a=parse_local("2026-12-10T23:59:58");
    const auto b=parse_local("2026-12-11 00:00:02");
    check(history_points(a,b,2)==std::vector<int64_t>{a,a+2000,b});
    try{parse_local("2026-02-30T00:00:00");check(false);}catch(const std::invalid_argument&){}
    try{history_points(a,a+300000,1);check(false);}catch(const std::invalid_argument&){}
    check(choose_frame(a,a-100,a+100)==-1);
    check(choose_frame(a,a-5001,a+100)==1);
    check(choose_frame(a,a-100,a+3001)==-1);
    check(choose_frame(a,0,a+3001)==0);
    check(choose_frame(a,0,a)==1);
    LiveRule r;
    r.start=22*3600;r.end=6*3600;
    check(r.slot(a)>=0);check(r.slot(b)>=0);
    check(r.slot(parse_local("2026-12-11T06:00:00"))<0);
    check(r.slot(parse_local("2026-12-11T21:59:59"))<0);
    r.last="2026-12-10";check(!r.eligible(b));
    r.last.clear();r.times={2};check(r.slot(b)==b);
    check(r.slot(b+60000)<0);
}
