#include "Core/CmdSystem.h"
#include "Render/Environment/AtmosphereLayout.h"
#include "Render/Environment/CloudBake.h"
#include "Render/Environment/PhysicalSky.h"
#include "Scene/SceneComponents.h"
#include "Render/Lighting/DiffuseSphericalHarmonics.h"

#include <array>
#include <cmath>
#include <cstdio>

namespace
{
using namespace Aurora;
int failures = 0;
void Check(bool condition, const char* test)
{
    if (!condition)
    {
        ++failures;
        std::fprintf(stderr,"AtmosphereTests: %s\n",test);
    }
}

void TestLayer()
{
    EnvironmentComponent env;
    std::string error;
    Check(!env.clouds_.enabled && env.mode_ == SceneEnvironmentMode::Studio, "Legacy defaults changed");
    Check(env.Deserialize({{"mode","physical_sky"}, {"clouds",{{"enabled",true}}}}, error), "Enable cloud layer");
    const nlohmann::json invalid = {{"clouds",{{"base_altitude_m",2600}}}};
    Check(!env.ApplyPatch(invalid,true,error) && !env.ApplyPatch(invalid,false,error), "Inverted cloud layer accepted");
    Check(!env.ApplyPatch({{"atmosphere",{{"lighting_altitude_m",1600}}}},false,error), "Reference inside layer");
    Check(env.clouds_.baseAltitudeM==1500 && env.atmosphere_.lightingAltitudeM==0, "Invalid edit leaked");
    Check(env.ApplyPatch({{"clouds",{{"seed",45},{"base_altitude_m",2600},{"top_altitude_m",3100}}}},
        false,error), "Atomic layer move rejected");
    EnvironmentComponent restored;
    Check(restored.Deserialize(env.Serialize(AgentDetailLevel::Full),error) &&
        restored.clouds_.seed==45 && restored.clouds_.baseAltitudeM==2600, "Cloud settings round trip");
}

void TestAtlas(bool low)
{
    AtmosphereLayout a(low);
    unsigned lastRow = 1, count = 0;
    for (unsigned level=0; level<a.levels; ++level)
    {
        const unsigned n = a.edge>>level;
        Check(a.MipY(level)==lastRow,"Mip strips must not overlap the SH table or other mips");
        Check(6*(n+2)<=a.AtlasWidth(),"Face border outside the lighting atlas");
        count += 6*(n+2)*(n+2);
        lastRow += n+2;
    }
    Check(lastRow==a.AtlasHeight() && count==a.FilterTexels(),"Incomplete GGX atlas coverage");
    Check(a.AerialWidth()*a.AerialHeight()==2*a.slices*a.TileWidth()*a.TileHeight(),
        "Aerial scattering and transmission must occupy disjoint halves");
    Check(a.TileWidth() == a.slices+2 && a.TileHeight()==(low?11u:20u),"Aerial border");
    Check(std::abs(AtmosphereLayout::FarCorner(1000,1,1) - 1000*std::sqrt(3.0)) < 1e-3,"Far corner");
}

void TestHarmonics(unsigned edge)
{
    // The input has a constant red channel plus known l=1 and l=2 modes.
    // Verify both the real-basis ordering and Lambert convolution / pi.
    DiffuseShProjection sh;
    double omega = 0;
    for (unsigned y=0; y<edge; ++y)
    for (unsigned x=0; x<edge; ++x)
    {
        const float u = 2*(x+0.5f)/edge-1, v = 2*(y+0.5f)/edge-1;
        const Vector3f directions[] = {{1,-v,-u},{-1,-v,u},{u,1,v},{u,-1,-v},{u,-v,1},{-u,-v,-1}};
        const double weight = DiffuseShProjection::CubeTexelSolidAngle(x,y,edge);
        for (auto d:directions)
        {
            d.Normalize();
            sh.AddSample(d,Vector3f(1,1+d.y,1+d.x*d.z),weight);
            omega += weight;
        }
    }
    const auto coeff = sh.ConvolveLambert();
    Check(std::abs(omega-4*3.141592653589793)<1e-8,"Solid angle of full sphere");
    Check(std::abs(coeff[0].x*0.282094791774-1)<1e-6,"Constant radiance must not lose another factor of pi");
    Check(std::abs(coeff[1].y*0.488602511903-2.0/3)<1e-6,"Linear y mode must use SH1");
    Check(std::abs(coeff[7].z*1.092548430592-0.25)<0.0005,"Quadratic xz mode must use SH7");
    for (unsigned k=1; k<9; ++k)
        Check(std::abs(coeff[k].x)<1e-6,"Isotropic radiance leaked into a higher band");
}

// Double-precision reference with equal-length intervals. Compare the 96-step
// distance-squared quadrature used by the GPU at the zenith and the horizon.
std::array<double,3> Transmission(double h, double mu, int samples, bool quadratic)
{
    constexpr double r = 6360.0, top = 6460.0;
    const double R = r+h;
    if (mu < -std::sqrt(h*(2*r+h))/R) return {0,0,0};
    const double length = std::sqrt((R*mu)*(R*mu)+(top-R)*(top+R))-R*mu;
    double rayleigh=0,mie=0,ozone=0,begin=0;
    for (int i=0; i<samples; ++i)
    {
        const double u = (i+1.0)/samples;
        const double end = length*(quadratic ? u*u : u);
        const double d = (begin+end)*0.5;
        const double height = std::sqrt(R*R+d*d+2*R*d*mu)-r;
        rayleigh += std::exp(-height/8)*(end-begin);
        mie += std::exp(-height/1.2)*(end-begin);
        const double density = 1-std::abs(height-25)/15;
        if (density>0) ozone += density*(end-begin);
        begin = end;
    }
    return {std::exp(-0.005802*rayleigh-0.004440*mie-0.000650*ozone),
            std::exp(-0.013558*rayleigh-0.004440*mie-0.001881*ozone),
            std::exp(-0.033100*rayleigh-0.004440*mie-0.000085*ozone)};
}

void TestTransmission()
{
    for (double mu : {0.0,0.01,0.2,1.0})
    for (double h : {0.0,0.002,1.5,20.0,99.99})
    {
        const auto ref = Transmission(h,mu,8192,false);
        const auto result = Transmission(h,mu,96,true);
        for (int i=0; i<3; ++i)
            Check(result[i]>=0 && result[i]<=1 && std::abs(ref[i]-result[i])<0.002,"Solar transmittance error");
    }
    const auto zenith = Transmission(0,1,96,true);
    const auto sunset = Transmission(0,0,96,true);
    Check(zenith[0]>zenith[2] && sunset[0]>sunset[2] && sunset[0]<zenith[0],"Solar extinction");
    Check(Transmission(0,-0.001,96,true)[0]==0,"Earth must occlude a below-horizon sun");
    Check(Transmission(1.5,-0.001,96,true)[0]>0,"Elevated observer sees a depressed horizon");
}
} // namespace

int main()
{
    TestLayer();
    TestAtlas(false);
    TestAtlas(true);
    RegisterAtmosphereCVars();
    RegisterCloudCVars();
    const auto& vars = GetCommandSystem();
    const AtmosphereLayout custom(false, 80, 16);
    Check(custom.width == 80 && custom.height == 45 && custom.edge == 64 &&
        custom.slices == 16 && custom.AerialWidth() == 144 && custom.AerialHeight() == 44,
        "sky dimensions are independent of the preset");
    Check(vars.ValidateCVarText("r.Atmosphere.AerialSlices","15")==CVarSetResult::InvalidValue &&
        vars.ValidateCVarText("r.Atmosphere.SkyWidth","31")==CVarSetResult::InvalidValue &&
        vars.ValidateCVarText("r.Atmosphere.ViewSteps","0")==CVarSetResult::InvalidValue &&
        vars.ValidateCVarText("r.Clouds.Width","511")==CVarSetResult::InvalidValue &&
        vars.ValidateCVarText("r.Clouds.Width","512")==CVarSetResult::Applied &&
        vars.ValidateCVarText("r.Clouds.ShadowSteps","3")==CVarSetResult::Applied,
        "cloud and atmosphere grid constraints");
    TestHarmonics(32);
    TestHarmonics(64);
    TestTransmission();
    return failures ? 1 : 0;
}
