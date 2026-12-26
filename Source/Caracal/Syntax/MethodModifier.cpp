#include <Caracal/Syntax/MethodModifier.h>

namespace Caracal
{
    std::string stringify(MethodModifier modifier)
    {
        switch (modifier)
        {
            case MethodModifier::None:
            {
                return std::string("None");
            }
            case MethodModifier::Public:
            {
                return std::string("Public");
            }
            case MethodModifier::Private:
            {
                return std::string("Private");
            }
            case MethodModifier::Static:
            {
                return std::string("Static");
            }
            default:
            {
                return std::string("Unknown");
            }
        }
    }
}
