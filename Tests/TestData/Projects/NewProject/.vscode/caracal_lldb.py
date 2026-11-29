import re
import lldb

# the debug names for slices and arrays like as [i32], const [i32], [i32; _] and [Box'i32]
ArrayTypeNamePattern = r"^(const )?\[.+\]$"
MaximumShownElementCount = 1000
MaximumSummaryElementCount = 10

def is_struct_type(sbtype):
    typeClass = sbtype.GetCanonicalType().GetTypeClass()
    return typeClass == lldb.eTypeClassStruct or typeClass == lldb.eTypeClassClass

def has_array_type_name(sbtype):
    return re.match(ArrayTypeNamePattern, sbtype.GetName()) is not None

def is_array(sbtype, internal_dict):
    return is_struct_type(sbtype) and has_array_type_name(sbtype)

def is_struct(sbtype, internal_dict):
    return is_struct_type(sbtype) and not has_array_type_name(sbtype)

def is_fixed_array(sbtype, internal_dict):
    return sbtype.GetCanonicalType().GetTypeClass() == lldb.eTypeClassArray

def struct_summary(value, internal_dict):
    fields = []
    for child in value:
        text = child.GetSummary()
        if text is None:
            text = child.GetValue()
        fields.append(f"{child.GetName()}={text}")
    return f"{value.GetTypeName()} {{{' '.join(fields)}}}"

# the Caracal name of fixed arrays, [i32; 4] in place of int[4]
def fixed_array_summary(value, internal_dict):
    count = value.GetNumChildren()
    elements = []
    for index in range(min(count, MaximumSummaryElementCount)):
        child = value.GetChildAtIndex(index)
        text = child.GetSummary()
        if text is None:
            text = child.GetValue()
        elements.append(text)
    if count > MaximumSummaryElementCount:
        elements.append("...")
    return f"[{value.GetType().GetArrayElementType().GetName()}; {count}] {{{', '.join(elements)}}}"

# reads _bytes.length bytes, not including the nul
def string_summary(value, internal_dict):
    byteArray = value.GetNonSyntheticValue().GetChildMemberWithName("_bytes").GetNonSyntheticValue()
    data = byteArray.GetChildMemberWithName("data").GetValueAsUnsigned()
    length = byteArray.GetChildMemberWithName("length").GetValueAsUnsigned()
    if length == 0:
        return '""'
    error = lldb.SBError()
    content = value.GetProcess().ReadMemory(data, length, error)
    if error.Fail():
        return f"<cannot read {length} bytes at {data:#x}>"
    return '"' + content.decode("utf-8", errors="replace") + '"'

def shown_element_count(length):
    if length > MaximumShownElementCount:
        return MaximumShownElementCount
    return length

def array_summary(value, internal_dict):
    fields = value.GetNonSyntheticValue()
    length = fields.GetChildMemberWithName("length").GetValueAsUnsigned()
    text = f"{value.GetTypeName()} length={length}"
    capacity = fields.GetChildMemberWithName("capacity")
    if capacity.IsValid():
        text += f" capacity={capacity.GetValueAsUnsigned()}"
    if length > MaximumShownElementCount:
        text += f", more than {MaximumShownElementCount} elements"
    return text

class ArrayElementProvider:
    def __init__(self, value, internal_dict):
        self.value = value
        self.update()

    def update(self):
        self.data = self.value.GetChildMemberWithName("data")
        self.length = self.value.GetChildMemberWithName("length").GetValueAsUnsigned()
        self.elementType = self.data.GetType().GetPointeeType()
        self.elementSize = self.elementType.GetByteSize()
        return False

    def has_children(self):
        return True

    def num_children(self):
        return shown_element_count(self.length)

    def get_child_index(self, name):
        match = re.match(r"^\[(\d+)\]$", name)
        if match is None:
            return -1
        return int(match.group(1))

    def get_child_at_index(self, index):
        if index < 0 or index >= self.num_children():
            return None
        address = self.data.GetValueAsUnsigned() + index * self.elementSize
        return self.value.CreateValueFromAddress(f"[{index}]", address, self.elementType)

def __lldb_init_module(debugger, internal_dict):
    debugger.HandleCommand("type summary add --recognizer-function --python-function caracal_lldb.struct_summary caracal_lldb.is_struct")
    debugger.HandleCommand("type summary add --recognizer-function --python-function caracal_lldb.fixed_array_summary caracal_lldb.is_fixed_array")
    debugger.HandleCommand("type summary add --python-function caracal_lldb.string_summary string")
    debugger.HandleCommand("type format add --format decimal i8 u8")
    debugger.HandleCommand("type summary add --expand --recognizer-function --python-function caracal_lldb.array_summary caracal_lldb.is_array")
    debugger.HandleCommand("type synthetic add --recognizer-function --python-class caracal_lldb.ArrayElementProvider caracal_lldb.is_array")
