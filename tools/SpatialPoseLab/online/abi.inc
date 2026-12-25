// One synchronous Push per 30 Hz input. The callback may only measure
// the images already supplied. Native exceptions must not cross the ABI.
struct Stream {
    WindowTracker win;
    DirectionHud::AnchorPositionGuard guard;
    NavigationHeight gps;
    int past=-1000,sampled=-1000;
    struct Packet{int i;double x,y,z,score;};
    std::deque<Packet> pending;
    double east=0,south=0;
    static Time clockOf(int t){return Time{}+20s+std::chrono::microseconds(t*1000000LL/60);}
    void push(int t,const double* d,const unsigned char* pix,double* row){
        if(t<=past)throw std::runtime_error("clock did not increase");
        if(t-past>15){win.Clear();guard={};gps={};east=south=0;pending.clear();sampled=-1000;}
        past=t;
        double hd=-1;
        if(t-sampled>=6 && (d[3]>0||d[4]>=0)){
            pending.push_back({t,d[0],d[1],d[2],d[3]});
            sampled=t;hd=d[4];
        }
        auto at=clockOf(t);
        while(!pending.empty()&&pending.front().i<=t-2){
            auto x=pending.front();pending.pop_front();
            if(x.score>.79){east=x.x;south=x.y;}
            gps.Observe(1,1,x.i,clockOf(x.i),x.x,x.y,int(x.z),float(x.score));
        }
        auto player=gps.Read(1,1,at,east,south);
        std::optional<Location> pos;
        Time measured{};
        if(player && at-player->at<=400ms){
            pos=Location{player->x,player->y,double(player->z)};
            measured=player->at;
        }
        std::optional<double> heading;
        if(hd>=0&&hd<360)heading=hd;
        timing={};
        auto start=Clock::now();
        cv::Mat image(384,890,CV_8U,const_cast<unsigned char*>(pix));
        auto w=win.Push(image,at,heading,pos,measured,{});
        auto& o=w.tracked;
        std::optional<DirectionHud::CameraView> camera;
        if(o.view)camera=DirectionHud::CameraView{o.view->pitch,0,o.horizontalFov,o.eastSpeed,o.southSpeed,o.rightOffset,o.adjustment, o.pivot};
        auto accepted=guard.Update(player,at,camera);
        auto v=w.fit.value_or(WindowFit{});
        auto p=pos.value_or(Location{});
        const auto offset = pos ? o.adjustment.Resolve(o.pivot, p[0], p[1], measured, at)
                                : DirectionHud::AnchorOffset{};
        double values[]={double(t),p[0],p[1],p[2],elapsed(at,measured),hd,double(int(o.source)),o.horizontalFov,o.rightOffset,w.instrument.boost,w.instrument.depression,v.pitch,v.sigma,v.span,v.shift,double(v.count),v.bias,v.correction[0],v.correction[1],v.correction[2],v.residual,double(v.aligned),milliseconds(start),w.tilt,w.turn,w.angle,w.spread,double(w.inliers),w.slope,w.speed,w.mismatch,o.view?o.view->pitch:-999.,offset.east,offset.south,offset.up,offset.yaw,o.eastSpeed,o.southSpeed,double(accepted&&accepted->at==measured),timing.flow,timing.solve,timing.calibration,timing.extra,timing.nearZ,timing.medianZ,timing.farZ,timing.samples,live.turn,live.vertical,timing.arm,timing.observability};
        static_assert(sizeof(values)/sizeof(double)==51);
        std::copy(std::begin(values),std::end(values),row);
        row[51]=timing.profile;
    }
};
extern "C" __declspec(dllexport) void* openStream(int threads) noexcept {
    try {cv::setNumThreads(threads);return new Stream();}
    catch(...){return nullptr;}
}
extern "C" __declspec(dllexport) void closeStream(Stream* p) noexcept {delete p;}
extern "C" __declspec(dllexport) int frame(Stream* ctx,int tick,const double* d,const unsigned char* p,double* out,Callback fn) noexcept {
    try{
        live.callback=fn;
        ctx->push(tick,d,p,out);
        live.callback=nullptr;
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
    catch(...){return 2;}
}
