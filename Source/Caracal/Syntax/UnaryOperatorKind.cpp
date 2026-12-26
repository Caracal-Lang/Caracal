#include <Caracal/Syntax/UnaryOperatorKind.h>

namespace Caracal
{
    std::string stringify(UnaryOperatorKind kind)
    {
        switch (kind)
        {
            case UnaryOperatorKind::LogicalNegation:
            {
                return std::string("LogicalNegation");
            }
            case UnaryOperatorKind::ValueNegation:
            {
                return std::string("ValueNegation");
            }
            case UnaryOperatorKind::ReferenceOf:
            {
                return std::string("ReferenceOf");
            }
            default:
            {
                return std::string("Unknown");
            }
        }
    }
}
