// One measurement at the frame boundary. No labels or future poses.
struct Measurement {
    Time at{},measured{};
    std::optional<Location> player;
    std::optional<NavigationHeight::Fix> fix;
    std::optional<WindowFit> fit;
    Optics optics;
    Spin raw;
    V vel{};
    double orbit=-999, heading=-1, tilt=0, turn=-999, lift=-999;
    bool key=false,correct=false,cut=false,jump=false;
    std::optional<DirectionHud::CameraView> view;
};
thread_local Measurement sample;
thread_local bool reference=false;
thread_local const unsigned char *cached=nullptr;
thread_local size_t cachedBytes=0;
static_assert(sizeof(PanPair)==16 && sizeof(Frame::Mark)==12);

void advance(Flow& f,const cv::Mat& image,bool key,Time at) {
    if(!cached){f.advance(image,key);return;}
    int64_t t;
    unsigned n[3];
    if(cachedBytes<20)throw std::runtime_error("short track record");
    std::memcpy(&t,cached,8);
    std::memcpy(n,cached+8,12);
    if(t!=at.time_since_epoch().count() || n[0]>512||n[1]>512||n[2]!=unsigned(key) ||
       cachedBytes!=20+16*n[0]+12*n[1])throw std::runtime_error("bad track record");
    f.pairs.resize(n[0]);f.marks.resize(n[1]);
    if(n[0])std::memcpy(f.pairs.data(),cached+20,16*n[0]);
    if(n[1])std::memcpy(f.marks.data(),cached+20+16*n[0],12*n[1]);
    cached=nullptr;
}
