#include "RoutePlanningServiceTestHost.h"
#include "Runtime/MarkerElevation.h"
#include "Runtime/NavigationHeight.h"
#include "Coordinate/CameraHeading.h"
#include "ImguiDraw/Routes/DirectionGlyph.h"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <iostream>

using namespace DirectionHud;
using Q = MarkerElevation::Match;
static void Check(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

static void CheckHeight() {
    using namespace std::chrono_literals;
    NavigationHeight h;
    const auto t = NavigationHeight::Clock::now();
    h.Observe(8,1,1,t,20,30,0,.97f);
    h.Observe(8,1,1,t,20,30,0,.97f);
    h.Observe(8,1,2,t+50ms,20,30,0,.4f);
    Check(!h.Read(8,1,t+50ms,20,30), "one frame or low score");
    h.Observe(8,1,3,t+80ms,20,30,0,.95f);
    Check(h.Read(8,1,t+100ms,20,30).value().z==0, "sea level");
    Check(!h.Read(8,2,t+100ms,20,30) && !h.Read(9,1,t+100ms,20,30) &&
          !h.Read(8,1,t+100ms,90,50) && !h.Read(8,1,t+700ms,20,30), "scene/teleport/expiry");
    h.Observe(8,1,4,t+160ms,20,30,-201,.97f);
    Check(!h.Read(8,1,t+190ms,20,30), "single bad sign or jump");
    h.Observe(8,1,5,t+240ms,20,30,-204,.97f);
    Check(h.Read(8,1,t+245ms,20,30).value().z==-204, "signed descent");
    ItemDatas item;
    item.itemId = "1584547955554992128";
    item.layer.stateId=8;
    item.layer.countryId=5;
    item.nameId="qzx_01";
    auto e=LookupMarkerElevation(item,{11452,-4959},1);
    Check(e.match==Q::Near && e.centimeters==35524, "surveyed chest");
    Check(!LookupMarkerElevation(item,{11452,-4958},1).Usable() &&
          !LookupMarkerElevation(item,{11452,-4959},2).Usable(), "moved or other gravity");
    item.layer.floorId="B1";
    Check(!LookupMarkerElevation(item,{11452,-4959},1).Usable(), "changed floor");
    item.layer.floorId.clear();
    item.layer.stopKind=StopKind::Free;
    Check(!LookupMarkerElevation(item,{11452,-4959},1).Usable(), "free identity");
}

static void CheckDirection() {
    const MarkerElevation z{0,Q::Near};
    Check(!Resolve(30,20,{},z,0), "unknown camera");
    Check(!Resolve(0,0,0,z,1), "arrived");
    auto vertical=Resolve(1,0,{},z,220).value();
    Check(vertical.verticalOnly && vertical.vertical==-1 && vertical.meters==220, "directly below");
    Check(Resolve(0,-40,0,z,-20)->vertical==1 && Resolve(0,-40,0,z,-20)->meters==20, "above");
    Check(Resolve(0,-40,0,{0,Q::Approximate},-20)->meters==0, "no false precision");
    Check(!Resolve(0,-40,0,{0,Q::Conflicting},-20)->vertical &&
          !Resolve(0,-40,0,{},100)->vertical && !Resolve(0,-40,0,z,{})->vertical, "horizontal fallback");
    Check(std::abs(Resolve(30,0,90,z,0)->yaw)<.001 &&
          std::abs(Resolve(0,30,90,z,0)->yaw-90*rad)<.001, "relative camera");
    Check(std::abs(Ease({179*rad},{-179*rad},.04).yaw)>178*rad,"shortest arc");
    for (int size : {124,185,246,370}) {
        cv::Mat tile(size,size,CV_8UC4,cv::Scalar(60,60,60,255));
        Check(!CameraHeading(tile), "flat tile");
        cv::circle(tile, {size/2,size/2}, size/12, {0,240,255,255}, -1);
        Check(!CameraHeading(tile), "no player-heading fallback");
        for (int angle=0;angle<360;angle+=7) {
            for(int y=0;y<size;y++) for(int x=0;x<size;x++) {
                const double a=std::atan2(x+.5-size*.506, size*.509-y-.5)/rad;
                const auto v=static_cast<unsigned char>(45+((x+y)%17)/3+
                    (std::abs(std::remainder(a-angle,360.))<32.5 ? 25 : 0));
                tile.at<cv::Vec4b>(y,x)={v,v,v,255};
            }
            cv::circle(tile, {size/3,size/4}, size/24, {220,230,255,255}, -1);
            auto heading = CameraHeading(tile);
            Check(heading && std::abs(std::remainder(*heading-angle,360.))<3,"camera fan");
        }
    }
}

static void Catalog(const std::filesystem::path& root) {
    int total=0, matched=0, usable=0, nearCount=0, chest=0, chestMatched=0, chestUsable=0;
    for (int scene : Scene::sceneIds) {
        std::ifstream in(root/("itemsData_"+Scene::SceneIdToName(scene)+".json"));
        Check(in.good(),"missing scene");
        MarkerCatalog::Json labels;
        auto catalog=MarkerCatalog::Read(in,scene,Scene::Find(scene)->kuroStateId,labels,LookupMarkerElevation);
        for(const auto& group : catalog->groups) for(const auto& item : group.items.itemsDatas) {
            const auto e = item.elevation;
            ++total;
            matched += e.match != Q::Missing;
            usable += e.Usable();
            nearCount += e.match == Q::Near;
            if (item.nameId.starts_with("qzx_") || item.nameId.starts_with("cx_")) {
                ++chest;
                chestMatched += e.match!=Q::Missing;
                chestUsable += e.Usable();
            }
        }
    }
    std::cout<<"points="<<total<<" matched="<<matched<<" usable="<<usable<<" near="<<nearCount
        <<" chests+tides="<<chest<<" matched="<<chestMatched<<" usable="<<chestUsable<<'\n';
}

// Optional offline preview on local gameplay frames. No fixture or personal screenshot is bundled.
struct Raster {
    cv::Mat image;
    static cv::Scalar Color(unsigned rgb) {
        return {double(rgb&255),double((rgb>>8)&255),double(rgb>>16)};
    }
    static cv::Point Pos(Point a) { return {cvRound(a.x*16),cvRound(a.y*16)}; }
    void Line(Point a, Point b,unsigned color,int,float width) {
        cv::line(image,Pos(a),Pos(b),Color(color),cvRound(width),cv::LINE_AA,4);
    }
    void Triangle(Point a, Point b, Point c,unsigned color,int) {
        const cv::Point pts[]{Pos(a),Pos(b),Pos(c)};
        cv::fillConvexPoly(image,pts,3,Color(color),cv::LINE_AA,4);
    }
    float LabelWidth(int meters,float s) const {
        return float(cv::getTextSize(std::to_string(meters)+"m",cv::FONT_HERSHEY_SIMPLEX,.5*s,1,nullptr).width);
    }
    void Label(Point at,int meters,float s,unsigned color,unsigned outline) {
        auto label=std::to_string(meters)+"m";
        const double scale=.5*s;
        int baseline=0;
        auto extent=cv::getTextSize(label,cv::FONT_HERSHEY_SIMPLEX,scale,1,&baseline);
        const cv::Point pos(cvRound(at.x-extent.width/2.),cvRound(at.y+extent.height/2.));
        for(int i : {3,1}) cv::putText(image,label,pos,cv::FONT_HERSHEY_SIMPLEX,scale,
            Color(i==3 ? outline : color),i,cv::LINE_AA);
    }
};

static void Preview(const std::string& root, const std::string& path, int index) {
    auto img=cv::imread(path);
    Check(!img.empty(),"missing gameplay image");
    std::cout<<"frame "<<index<<" camera";
    for(int width : {1280,1920,2560}) {
        cv::Mat resized;
        cv::resize(img,resized,{width,cvRound(img.rows*double(width)/img.cols)},0,0,cv::INTER_AREA);
        auto found=CameraHeading(resized(hud::MapBox(resized.size(),hud::kMinimap)));
        std::cout<<" "<<width<<"="<<found.value_or(-1);
    }
    std::cout<<'\n';
    auto layout=Place(img.cols,img.rows);
    const int w=220,h=210;
    cv::Mat grid(h*3,w*5,img.type());
    for(int i=0;i<15;++i) {
        const double yaw = (i%5)*45*rad;
        const double range = i==14?1:32;
        auto cue=Resolve(range*std::sin(yaw),-range*std::cos(yaw),0,{(1-i/5)*3700,Q::Near},0).value();
        const cv::Rect roi(int(layout.center.x)-w/2,int(layout.center.y)-h/2,w,h);
        Raster raster{img(roi).clone()};
        Paint(raster,{{w/2.f,h/2.f},layout.scale},cue);
        raster.image.copyTo(grid(cv::Rect((i%5)*w,(i/5)*h,w,h)));
    }
    Raster frame{img.clone()};
    const double yaw = (index*80+25)*rad;
    auto cue=Resolve(45*std::sin(yaw),-45*std::cos(yaw),0,{(1-index)*5100,Q::Near},0).value();
    if (index<2) {
        // Recreate the two reciprocal views from the field survey.
        const auto camera = CameraHeading(img(hud::MapBox(img.size(),hud::kMinimap)));
        const auto surveyed = index==0 ? Resolve(5,63,camera,{12160,Q::Near},356)
                                       : Resolve(-4,-64,camera,{35524,Q::Near},123);
        if (surveyed) cue = *surveyed;
    }
    Paint(frame,layout,cue);
    cv::resize(frame.image,frame.image,{1440,cvRound(img.rows*1440./img.cols)},0,0,cv::INTER_AREA);
    Check(cv::imwrite(root+"/grid"+std::to_string(index)+".png",grid) &&
        cv::imwrite(root+"/view"+std::to_string(index)+".png",frame.image),"save previews");
}
int main(int argc,char** argv) try {
    CheckHeight();
    CheckDirection();
    if (argc==3 && std::string(argv[1])=="--catalog") Catalog(argv[2]);
    if (argc>=4 && std::string(argv[1])=="--render")
        for(int i=3;i<argc;++i) Preview(argv[2],argv[i],i-3);
    std::cout<<"Direction tests passed\n";
    return 0;
} catch(const std::exception& e) {
    std::cerr<<"FAIL "<<e.what()<<'\n';
    return 1;
}
