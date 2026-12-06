#pragma once

#if defined(_MSC_VER)
#pragma warning(disable : 4003)
#endif

#include <algorithm>
#include <assert.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "Math/AurMath.h"
#include "Math/Color.h"
#include "Math/Vector.h"
#include "Math/Matrix.h"
#include "Math/Quaternion.h"
#include "Math/MathFunction.h"

#include "Core/Types.h"

namespace Aurora
{
    using std::enable_shared_from_this;
    using std::ifstream;
    using std::list;
    using std::make_pair;
    using std::make_shared;
    using std::make_unique;
    using std::map;
    using std::max;
    using std::min;
    using std::move;
    using std::ofstream;
    using std::pair;
    using std::set;
    using std::shared_ptr;
    using std::string;
    using std::stringstream;
    using std::unique_ptr;
    using std::vector;
    using std::weak_ptr;
    using std::wstring;

    using String = std::string;
    using StringStream = std::stringstream;

    template<class T>
    using Array = std::vector<T>;
}
