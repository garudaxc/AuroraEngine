#pragma once

#if !defined(__ANDROID__)
#pragma warning(disable : 4003)
#include <Windows.h>
#include <io.h>
#endif

#include <assert.h>
#include <memory>
#include <limits>
#include <string>
#include <sstream>
#include <vector>
#include <list>
#include <set>
#include <map>
#include <iterator>
#include <algorithm>

#include "rapidjson/document.h"
#include "rapidjson/writer.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/prettywriter.h"
#include "rapidjson/filereadstream.h"
#include "rapidjson/filewritestream.h"

#include "Math/AurMath.h"
#include "Math/Color.h"
#include "Math/Vector.h"
#include "Math/Matrix.h"
#include "Math/Quaternion.h"
#include "Math/MathFunction.h"

#include "Core/Types.h"


using namespace std;
using namespace rapidjson;

namespace Aurora
{
    using String = std::string;
    using StringStream = std::stringstream;

    template<class  T>
    using Array = std::vector<T>;
    
    
}
