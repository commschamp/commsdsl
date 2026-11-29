//
// Copyright 2019 - 2026 (C). Alex Robenko. All rights reserved.
//
// SPDX-License-Identifier: Apache-2.0
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "CommsMessage.h"

#include "CommsField.h"
#include "CommsGenerator.h"
#include "CommsOptionalField.h"
#include "CommsSchema.h"

#include "commsdsl/gen/comms.h"
#include "commsdsl/gen/strings.h"
#include "commsdsl/gen/util.h"

#include "commsdsl/parse/ParseSetField.h"

#include <algorithm>
#include <cassert>
#include <fstream>
#include <iterator>
#include <numeric>
#include <utility>

namespace comms = commsdsl::gen::comms;
namespace strings = commsdsl::gen::strings;
namespace util = commsdsl::gen::util;

namespace commsdsl2comms
{

namespace
{

[[nodiscard]] bool commsHasOrigCodeInternal(commsdsl::parse::ParseOverrideType value)
{
    return (value != commsdsl::parse::ParseOverrideType_Replace);
}

[[nodiscard]] bool commsIsOverrideCodeAllowedInternal(commsdsl::parse::ParseOverrideType value)
{
    return (value != commsdsl::parse::ParseOverrideType_None);
}

[[nodiscard]] bool commsIsOverrideCodeRequiredInternal(commsdsl::parse::ParseOverrideType value)
{
    return
        (value == commsdsl::parse::ParseOverrideType_Replace) ||
        (value == commsdsl::parse::ParseOverrideType_Extend);
}

[[nodiscard]] std::pair<const CommsField*, std::string> commsFindInterfaceFieldInternal(const CommsGenerator& generator, const std::string& refStr)
{
    auto& currSchema = CommsSchema::commsCast(generator.genCurrentSchema());
    auto* field = currSchema.commsFindValidInterfaceReferencedField(refStr);
    if (field == nullptr) {
        generator.genLogger().genError("Failed to find interface field \"" + refStr + "\".");
        assert(false);
        return std::make_pair(nullptr, std::string());
    }

    auto dotPos = refStr.find(".");
    if (refStr.size() < dotPos) {
        return std::make_pair(field, std::string());
    }

    return std::make_pair(field, refStr.substr(dotPos + 1));
}

[[nodiscard]] std::string commsInterfaceFieldAccStrInternal(const CommsField& field)
{
    return strings::genTransportFieldAccessPrefixStr() + comms::genAccessName(field.commsGenField().genParseObj().parseName()) + "()";
}

void commsUpdateConstructBoolInternal(const CommsGenerator& generator, const commsdsl::parse::ParseOptCondExpr& cond, util::GenStringsList& code)
{
    assert(cond.parseOp().empty() || (cond.parseOp() == "!"));
    auto& right = cond.parseRight();
    assert(!right.empty());
    assert(right[0] == strings::genInterfaceFieldRefPrefix());

    auto lastSepPos = right.find_last_of(".");
    assert(lastSepPos < right.size());
    if (right.size() <= lastSepPos) {
        return;
    }

    auto fieldInfo = commsFindInterfaceFieldInternal(generator, right.substr(1, lastSepPos - 1U));
    if (fieldInfo.first == nullptr) {
        assert(false); // Should not happen
        return;
    }

    auto fieldAccess = fieldInfo.first->commsFieldAccessStr(fieldInfo.second, commsInterfaceFieldAccStrInternal(*fieldInfo.first));
    auto accSep = right.find_first_of(".");
    assert(accSep < right.size());
    auto accStr = right.substr(accSep + 1U);
    generator.genLogger().genError("!!! Looking for " + accStr);
    auto accInfo = fieldInfo.first->commsGenField().genProcessInnerRef(accStr);
    if (accInfo.m_field == nullptr) {
        accInfo = commsdsl::gen::GenField::genProcessMemberRef(fieldInfo.first->commsGenField().genMembers(), accStr);
    }
    assert(accInfo.m_field != nullptr);
    assert(accInfo.m_refType == commsdsl::gen::GenField::FieldRefType_InnerValue);

    auto parseObj = accInfo.m_field->genParseObj();
    if (parseObj.parseKind() != commsdsl::parse::ParseField::ParseKind::Set) {
        generator.genLogger().genError("Not set field: " + parseObj.parseInnerRef() + " for condition: " + right);
        [[maybe_unused]] static constexpr bool Should_not_happen = false;
        assert(Should_not_happen);
        return;
    }

    commsdsl::parse::ParseSetField parseSetObj(parseObj);
    auto accName = right.substr(lastSepPos + 1U);
    auto& bits = parseSetObj.parseBits();
    auto bitIter = bits.find(accName);
    if (bitIter != bits.end()) {
        static const std::string TrueStr("true");
        static const std::string FalseStr("false");

        auto* valStr = &TrueStr;
        if (!cond.parseOp().empty()) {
            valStr = &FalseStr;
        }

        static const std::string Templ =
            "Base::#^#ACC#$#.setBitValue_#^#NAME#$#(#^#VAL#$#);\n";

        util::GenReplacementMap repl = {
            {"ACC", std::move(fieldAccess)},
            {"NAME", accName},
            {"VAL", *valStr},
        };

        code.push_back(util::genProcessTemplate(Templ, repl));
        return;
    }

    auto& masks = parseSetObj.parseMasks();
    auto maskIter = masks.find(accName);
    if (maskIter != masks.end()) {
        static const std::string SetFunc("setBits");
        static const std::string ClearFunc("clearBits");

        auto* func = &SetFunc;
        if (!cond.parseOp().empty()) {
            func = &ClearFunc;
        }

        static const std::string Templ =
            "Base::#^#ACC#$#.#^#FUNC#$#_#^#NAME#$#();\n";

        util::GenReplacementMap repl = {
            {"ACC", std::move(fieldAccess)},
            {"NAME", accName},
            {"FUNC", *func},
        };

        code.push_back(util::genProcessTemplate(Templ, repl));
        return;
    }

    generator.genLogger().genError("Failed to find bit / mask \"" + accName + "\" in " + parseObj.parseInnerRef());
    [[maybe_unused]] static constexpr bool Should_not_happen = false;
    assert(Should_not_happen);
}

void commsUpdateConstructExprInternal(
    const CommsGenerator& generator,
    const commsdsl::parse::ParseOptCondExpr& cond,
    util::GenStringsList& code)
{
    auto& left = cond.parseLeft();
    if (left.empty()) {
        commsUpdateConstructBoolInternal(generator, cond, code);
        return;
    }

    assert(left[0] == strings::genInterfaceFieldRefPrefix());
    auto leftInfo = commsFindInterfaceFieldInternal(generator, left.substr(1));
    if (leftInfo.first == nullptr) {
        assert(false); // Should not happen
        return;
    }

    assert(cond.parseOp() == "=");
    auto& right = cond.parseRight();
    assert(!right.empty());

    auto leftFieldAccess = leftInfo.first->commsFieldAccessStr(leftInfo.second, commsInterfaceFieldAccStrInternal(*leftInfo.first));

    auto castPrefix = strings::genTransportFieldTypeAccessPrefixStr() + comms::genAccessName(leftInfo.first->commsGenField().genParseObj().parseName()) + "::";
    std::string castType = leftInfo.first->commsCompValueCastType(leftInfo.second, castPrefix);
    std::string valStr;
    if (right[0] == strings::genInterfaceFieldRefPrefix()) {
        auto rightInfo = commsFindInterfaceFieldInternal(generator, right.substr(1));
        if (rightInfo.first == nullptr) {
            assert(false); // Should not happen
            return;
        }

        valStr = rightInfo.first->commsValueAccessStr(rightInfo.second, commsInterfaceFieldAccStrInternal(*rightInfo.first));
    }
    else {
        valStr = leftInfo.first->commsCompPrepValueStr(leftInfo.second, right);
    }

    static const std::string Templ =
        "Base::#^#ACC#$#.value() = static_cast<typename Base::#^#CAST#$#>(#^#VAL#$#);\n";

    util::GenReplacementMap repl = {
        {"ACC", std::move(leftFieldAccess)},
        {"CAST", std::move(castType)},
        {"VAL", std::move(valStr)}
    };

    code.push_back(util::genProcessTemplate(Templ, repl));
}

void commsUpdateConstructCodeInternal(const CommsGenerator& generator, const commsdsl::parse::ParseOptCond& cond, util::GenStringsList& code)
{
    assert(cond.parseValid());
    if (cond.parseKind() == commsdsl::parse::ParseOptCond::ParseKind::Expr) {
        commsdsl::parse::ParseOptCondExpr exprCond(cond);
        commsUpdateConstructExprInternal(generator, exprCond, code);
        return;
    }

    assert(cond.parseKind() == commsdsl::parse::ParseOptCond::ParseKind::List);
    commsdsl::parse::ParseOptCondList listCond(cond);
    assert(listCond.parseType() == commsdsl::parse::ParseOptCondList::ParseType::And);
    auto conditions = listCond.parseConditions();
    for (auto& c : conditions) {
        commsUpdateConstructCodeInternal(generator, c, code);
    }
}

} // namespace

CommsMessage::CommsMessage(CommsGenerator& generator, commsdsl::parse::ParseMessage parseObj, commsdsl::gen::GenElem* parent) :
    GenBase(generator, parseObj, parent)
{
}

CommsMessage::~CommsMessage() = default;

std::string CommsMessage::commsDefaultOptions() const
{
    return commsCustomizationOptionsInternal(&CommsField::commsDefaultOptions, nullptr, false);
}

std::string CommsMessage::commsClientDefaultOptions() const
{
    return commsCustomizationOptionsInternal(nullptr, &CommsMessage::commsClientExtraCustomizationOptionsInternal, true);
}

std::string CommsMessage::commsServerDefaultOptions() const
{
    return commsCustomizationOptionsInternal(nullptr, &CommsMessage::commsServerExtraCustomizationOptionsInternal, true);
}

std::string CommsMessage::commsDataViewDefaultOptions() const
{
    return commsCustomizationOptionsInternal(&CommsField::commsDataViewDefaultOptions, nullptr, true);
}

std::string CommsMessage::commsBareMetalDefaultOptions() const
{
    return commsCustomizationOptionsInternal(&CommsField::commsBareMetalDefaultOptions, nullptr, true);
}

bool CommsMessage::genPrepareImpl()
{
    if (!GenBase::genPrepareImpl()) {
        return false;
    }

    if (!commsCopyCodeFromInternal()) {
        return false;
    }

    auto obj = genParseObj();

    bool overrides =
        commsPrepareOverrideInternal(obj.parseReadOverride(), "read", &CommsMessage::commsCustomReadCodeInternal, m_customCode.m_read, &m_customCode.m_hasRead) &&
        commsPrepareOverrideInternal(obj.parseWriteOverride(), "write", &CommsMessage::commsCustomWriteCodeInternal, m_customCode.m_write, &m_customCode.m_hasWrite) &&
        commsPrepareOverrideInternal(obj.parseRefreshOverride(), "refresh", &CommsMessage::commsCustomRefreshCodeInternal, m_customCode.m_refresh, &m_customCode.m_hasRefresh) &&
        commsPrepareOverrideInternal(obj.parseLengthOverride(), "length", &CommsMessage::commsCustomLengthCodeInternal, m_customCode.m_length, &m_customCode.m_hasLength) &&
        commsPrepareOverrideInternal(obj.parseValidOverride(), "valid", &CommsMessage::commsCustomValidCodeInternal, m_customCode.m_valid, &m_customCode.m_hasValid) &&
        commsPrepareOverrideInternal(obj.parseNameOverride(), "name", &CommsMessage::commsCustomNameCodeInternal, m_customCode.m_name, &m_customCode.m_hasName)
        ;

    if (!overrides) {
        return false;
    }

    auto& generator = genGenerator();
    auto inputCodePrefix = comms::genInputCodeRelPathFor(*this, generator);
    CommsCustomCode customCodeTmp;
    customCodeTmp.m_constructBody = generator.genReadCodeInjectCode(inputCodePrefix + strings::genConstructBodyFileSuffixStr(), "Replace default constructor body only", &customCodeTmp.m_hasConstructBody);
    customCodeTmp.m_inc = generator.genReadCodeInjectCode(inputCodePrefix + strings::genIncFileSuffixStr(), "Add includes", &customCodeTmp.m_hasInc);
    customCodeTmp.m_public = generator.genReadCodeInjectCode(inputCodePrefix + strings::genPublicFileSuffixStr(), "Add extra public code", &customCodeTmp.m_hasPublic);
    customCodeTmp.m_protected = generator.genReadCodeInjectCode(inputCodePrefix + strings::genProtectedFileSuffixStr(), "Add extra protected code", &customCodeTmp.m_hasProtected);
    customCodeTmp.m_private = generator.genReadCodeInjectCode(inputCodePrefix + strings::genPrivateFileSuffixStr(), "Add extra private code", &customCodeTmp.m_hasPrivate);
    customCodeTmp.m_append = generator.genReadCodeInjectCode(inputCodePrefix + strings::genAppendFileSuffixStr(), "Append here", &customCodeTmp.m_hasAppend);

    CommsField::commsAssignCustomCode(customCodeTmp.m_constructBody, customCodeTmp.m_hasConstructBody, m_customCode.m_constructBody, m_customCode.m_hasConstructBody);
    CommsField::commsAppendCustomCode(customCodeTmp.m_inc, customCodeTmp.m_hasInc, m_customCode.m_inc, m_customCode.m_hasInc);
    CommsField::commsAppendCustomCode(customCodeTmp.m_public, customCodeTmp.m_hasPublic, m_customCode.m_public, m_customCode.m_hasPublic);
    CommsField::commsAppendCustomCode(customCodeTmp.m_protected, customCodeTmp.m_hasProtected, m_customCode.m_protected, m_customCode.m_hasProtected);
    CommsField::commsAppendCustomCode(customCodeTmp.m_private, customCodeTmp.m_hasPrivate, m_customCode.m_private, m_customCode.m_hasPrivate);
    CommsField::commsAppendCustomCode(customCodeTmp.m_append, customCodeTmp.m_hasAppend, m_customCode.m_append, m_customCode.m_hasAppend);

    m_extraCustomCode.m_construct = generator.genReadCodeInjectCode(inputCodePrefix + strings::genConstructFileSuffixStr(), "Replace default constructor", &m_extraCustomCode.m_hasConstruct);
    m_extraCustomCode.m_extend = generator.genReadCodeInjectCode(inputCodePrefix + strings::genExtendFileSuffixStr(), "Extend class", &m_extraCustomCode.m_hasExtend);

    m_commsFields = CommsField::commsTransformFieldsList(genFields());
    m_bundledReadPrepareCodes.reserve(m_commsFields.size());
    m_bundledRefreshCodes.reserve(m_commsFields.size());
    for (auto* m : m_commsFields) {
        m_bundledReadPrepareCodes.push_back(m->commsDefBundledReadPrepareFuncBody(m_commsFields));
        m_bundledRefreshCodes.push_back(m->commsDefBundledRefreshFuncBody(m_commsFields));
    }

    commsPrepareConstructCodeInternal();
    return true;
}

bool CommsMessage::genWriteImpl() const
{
    return
        commsWriteCommonInternal() &&
        commsWriteDefInternal();
}

bool CommsMessage::commsCopyCodeFromInternal()
{
    auto obj = genParseObj();
    auto& copyFrom = obj.parseCopyCodeFrom();
    if (copyFrom.empty()) {
        return true;
    }

    auto* origMsg = genGenerator().genFindMessage(copyFrom);
    if (origMsg == nullptr) {
        genGenerator().genLogger().genError(
            "Failed to find referenced field \"" + copyFrom + "\" for copying overriding code.");
        assert(false); // Should not happen
        return false;
    }

    genGenerator().genLogger().genDebug(
        "Copying code: " + origMsg->genName() + " -> " + genName());

    auto* commsMsg = dynamic_cast<CommsMessage*>(origMsg);
    assert(commsMsg != nullptr);
    m_customCode = commsMsg->m_customCode;
    return true;
}

bool CommsMessage::commsPrepareOverrideInternal(
    commsdsl::parse::ParseOverrideType type,
    const std::string& name,
    CommsCustomCodeFunc codeFunc,
    std::string& code,
    bool* hasCode)
{
    auto updateHasCodeFlag =
        [hasCode](bool val)
        {
            if (hasCode != nullptr) {
                *hasCode = val;
            }
        };

    do {
        if (!commsIsOverrideCodeAllowedInternal(type)) {
            code.clear();
            updateHasCodeFlag(false);
            break;
        }

        bool hasCodeTmp = false;
        auto customCode = (this->*codeFunc)(hasCodeTmp);
        if ((hasCodeTmp) || (code.empty())) {
            code = std::move(customCode);
            updateHasCodeFlag(hasCodeTmp);
            break;
        }

    } while (false);

    if (code.empty() && commsIsOverrideCodeRequiredInternal(type)) {
        genGenerator().genLogger().genError(
            "Overriding \"" + name + "\" operation is not provided in injected code for message \"" +
            genParseObj().parseExternalRef() + "\".");
        return false;
    }

    return true;
}

std::string CommsMessage::commsCustomReadCodeInternal(bool& hasRealCode) const
{
    auto relPath = comms::genInputCodeRelPathFor(*this, genGenerator());
    auto& generator = genGenerator();
    bool hasFullFunc = false;
    bool hasBody = false;
    auto code = generator.genReadCodeInjectCode(relPath + strings::genReadFileSuffixStr(), "Override full doRead() function", &hasFullFunc);
    std::string bodyCode;
    if (!hasFullFunc) {
        bodyCode = generator.genReadCodeInjectCode(relPath + strings::genReadBodyFileSuffixStr(), "Override body only of doRead() function", &hasBody);
    }

    hasRealCode = hasFullFunc || hasBody;
    if (hasFullFunc) {
        return code;
    }

    if (!hasRealCode) {
        return code + bodyCode;
    }

    static const std::string Templ =
        "/// @brief Custom read functionality\n"
        "template <typename TIter>\n"
        "comms::ErrorStatus doRead(TIter& iter, std::size_t len)\n"
        "{\n"
        "    #^#BODY#$#\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"BODY", std::move(bodyCode)},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsCustomWriteCodeInternal(bool& hasRealCode) const
{
    auto& generator = genGenerator();
    auto relPath = comms::genInputCodeRelPathFor(*this, generator);
    bool hasFullFunc = false;
    bool hasBody = false;
    auto code = generator.genReadCodeInjectCode(relPath + strings::genWriteFileSuffixStr(), "Override full doWrite() function", &hasFullFunc);
    std::string bodyCode;
    if (!hasFullFunc) {
        bodyCode = generator.genReadCodeInjectCode(relPath + strings::genWriteBodyFileSuffixStr(), "Override body only of doWrite() function", &hasBody);
    }

    hasRealCode = hasFullFunc || hasBody;
    if (hasFullFunc) {
        return code;
    }

    if (!hasRealCode) {
        return code + bodyCode;
    }

    static const std::string Templ =
        "/// @brief Custom write functionality\n"
        "template <typename TIter>\n"
        "comms::ErrorStatus doWrite(TIter& iter, std::size_t len) const\n"
        "{\n"
        "    #^#BODY#$#\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"BODY", std::move(bodyCode)},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsCustomRefreshCodeInternal(bool& hasRealCode) const
{
    auto relPath = comms::genInputCodeRelPathFor(*this, genGenerator());
    auto& generator = genGenerator();
    bool hasFullFunc = false;
    bool hasBody = false;
    auto code = generator.genReadCodeInjectCode(relPath + strings::genRefreshFileSuffixStr(), "Override full doRefresh() function", &hasFullFunc);
    std::string bodyCode;
    if (!hasFullFunc) {
        bodyCode = generator.genReadCodeInjectCode(relPath + strings::genRefreshBodyFileSuffixStr(), "Override body only of doRefresh() function", &hasBody);
    }

    hasRealCode = hasFullFunc || hasBody;
    if (hasFullFunc) {
        return code;
    }

    if (!hasRealCode) {
        return code + bodyCode;
    }

    static const std::string Templ =
        "/// @brief Custom refresh functionality\n"
        "bool doRefresh()\n"
        "{\n"
        "    #^#BODY#$#\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"BODY", std::move(bodyCode)},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsCustomLengthCodeInternal(bool& hasRealCode) const
{
    auto relPath = comms::genInputCodeRelPathFor(*this, genGenerator());
    auto& generator = genGenerator();
    bool hasFullFunc = false;
    bool hasBody = false;
    auto code = generator.genReadCodeInjectCode(relPath + strings::genLengthFileSuffixStr(), "Override full doLength() function", &hasFullFunc);
    std::string bodyCode;
    if (!hasFullFunc) {
        bodyCode = generator.genReadCodeInjectCode(relPath + strings::genLengthBodyFileSuffixStr(), "Override body only of doLength() function", &hasBody);
    }

    hasRealCode = hasFullFunc || hasBody;
    if (hasFullFunc) {
        return code;
    }

    if (!hasRealCode) {
        return code + bodyCode;
    }

    static const std::string Templ =
        "/// @brief Custom length calculation functionality\n"
        "std::size_t doLength() const\n"
        "{\n"
        "    #^#BODY#$#\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"BODY", std::move(bodyCode)},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsCustomValidCodeInternal(bool& hasRealCode) const
{
    auto relPath = comms::genInputCodeRelPathFor(*this, genGenerator());
    auto& generator = genGenerator();
    bool hasFullFunc = false;
    bool hasBody = false;
    auto code = generator.genReadCodeInjectCode(relPath + strings::genValidFileSuffixStr(), "Override full doValid() function", &hasFullFunc);
    std::string bodyCode;
    if (!hasFullFunc) {
        bodyCode = generator.genReadCodeInjectCode(relPath + strings::genValidBodyFileSuffixStr(), "Override body only of doValid() function", &hasBody);
    }

    hasRealCode = hasFullFunc || hasBody;
    if (hasFullFunc) {
        return code;
    }

    if (!hasRealCode) {
        return code + bodyCode;
    }

    static const std::string Templ =
        "/// @brief Custom validity check functionality\n"
        "bool doValid() const\n"
        "{\n"
        "    #^#BODY#$#\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"BODY", std::move(bodyCode)},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsCustomNameCodeInternal(bool& hasRealCode) const
{
    auto relPath = comms::genInputCodeRelPathFor(*this, genGenerator());
    auto& generator = genGenerator();
    bool hasFullFunc = false;
    bool hasBody = false;
    auto code = generator.genReadCodeInjectCode(relPath + strings::genNameFileSuffixStr(), "Override full doName() function", &hasFullFunc);
    std::string bodyCode;
    if (!hasFullFunc) {
        bodyCode = generator.genReadCodeInjectCode(relPath + strings::genNameBodyFileSuffixStr(), "Override body only of doName() function", &hasBody);
    }

    hasRealCode = hasFullFunc || hasBody;
    if (hasFullFunc) {
        return code;
    }

    if (!hasRealCode) {
        return code + bodyCode;
    }

    static const std::string Templ =
        "/// @brief Name of the message.\n"
        "static const char* doName()\n"
        "{\n"
        "    #^#BODY#$#\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"BODY", std::move(bodyCode)},
    };

    return util::genProcessTemplate(Templ, repl);
}

bool CommsMessage::commsWriteCommonInternal() const
{
    auto& gen = genGenerator();
    auto filePath = comms::genCommonHeaderPathFor(*this, gen);

    auto& logger = gen.genLogger();
    logger.genInfo("Generating " + filePath);

    auto dirPath = util::genPathUp(filePath);
    assert(!dirPath.empty());
    if (!gen.genCreateDirectory(dirPath)) {
        return false;
    }

    std::ofstream stream(filePath);
    if (!stream) {
        logger.genError("Failed to open \"" + filePath + "\" for writing.");
        return false;
    }

    static const std::string Templ =
        "#^#GENERATED#$#\n"
        "/// @file\n"
        "/// @brief Contains common template parameters independent functionality of\n"
        "///    @ref #^#SCOPE#$# message and its fields.\n\n"
        "#pragma once\n\n"
        "#^#INCLUDES#$#\n"
        "#^#NS_BEGIN#$#\n"
        "#^#FIELDS_COMMON#$#\n"
        "/// @brief Common types and functions of\n"
        "///     @ref #^#SCOPE#$# message.\n"
        "struct #^#NAME#$#Common\n"
        "{\n"
        "    #^#BODY#$#\n"
        "};\n\n"
        "#^#NS_END#$#\n\n";
    ;

    util::GenReplacementMap repl = {
        {"GENERATED", CommsGenerator::commsFileGeneratedComment()},
        {"SCOPE", comms::genScopeFor(*this, gen)},
        {"INCLUDES", commsCommonIncludesInternal()},
        {"NS_BEGIN", comms::genNamespaceBeginFor(*this, gen)},
        {"NS_END", comms::genNamespaceEndFor(*this, gen)},
        {"FIELDS_COMMON", commsCommonFieldsCodeInternal()},
        {"NAME", comms::genClassName(genParseObj().parseName())},
        {"BODY", commsCommonBodyInternal()},
    };

    stream << util::genProcessTemplate(Templ, repl, true);
    stream.flush();
    return stream.good();
}

bool CommsMessage::commsWriteDefInternal() const
{
    auto& gen = genGenerator();
    auto writeFunc =
        [&gen](const std::string& filePath, const std::string& content)
        {
            auto& logger = gen.genLogger();
            logger.genInfo("Generating " + filePath);

            std::ofstream stream(filePath);
            if (!stream) {
                logger.genError("Failed to open \"" + filePath + "\" for writing.");
                return false;
            }

            stream << content;
            stream.flush();
            return stream.good();
        };

    auto genFilePath = comms::genHeaderPathFor(*this, gen);
    auto inputRelPath = comms::genInputCodeRelPathFor(*this, gen);
    bool codeReplaced = false;
    auto replaceCode = genGenerator().genReadCodeInjectCode(inputRelPath + strings::genReplaceFileSuffixStr(), "Replace the whole file", &codeReplaced);
    if (codeReplaced) {
        return writeFunc(genFilePath, replaceCode);
    }

    static const std::string Templ =
        "#^#GENERATED#$#\n"
        "#^#REPLACE#$#\n"
        "/// @file\n"
        "/// @brief Contains definition of <b>\"#^#MESSAGE_NAME#$#\"</b> message and its fields.\n"
        "\n"
        "#pragma once\n"
        "\n"
        "#^#INCLUDES#$#\n"
        "#^#CUSTOM_INCLUDES#$#\n\n"
        "#^#NS_BEGIN#$#\n"
        "/// @brief Fields of @ref #^#CLASS_NAME#$#.\n"
        "/// @tparam TOpt Extra options\n"
        "/// @see @ref #^#CLASS_NAME#$#\n"
        "/// @headerfile #^#MESSAGE_HEADERFILE#$#\n"
        "template <typename TOpt = #^#OPTIONS#$#>\n"
        "struct #^#CLASS_NAME#$#Fields\n"
        "{\n"
        "    #^#FIELDS_DEF#$#\n"
        "    /// @brief All the fields bundled in std::tuple.\n"
        "    using All = std::tuple<\n"
        "        #^#FIELDS_LIST#$#\n"
        "    >;\n"
        "};\n"
        "\n"
        "/// @brief Definition of <b>\"#^#MESSAGE_NAME#$#\"</b> message class.\n"
        "/// @details\n"
        "#^#DOC_DETAILS#$#\n"
        "///     See @ref #^#CLASS_NAME#$#Fields for definition of the fields this message contains.\n"
        "/// @tparam TMsgBase Base (interface) class.\n"
        "/// @tparam TOpt Extra options\n"
        "/// @headerfile #^#MESSAGE_HEADERFILE#$#\n"
        "#^#DEPRECATED#$#\n"
        "template <typename TMsgBase, typename TOpt = #^#OPTIONS#$#>\n"
        "class #^#CLASS_NAME#$##^#SUFFIX#$# : public\n"
        "    #^#BASE#$#\n"
        "{\n"
        "    // Redefinition of the base class type\n"
        "    using Base =\n"
        "        #^#BASE#$#;\n"
        "\n"
        "#^#PUBLIC#$#\n"
        "#^#PROTECTED#$#\n"
        "#^#PRIVATE#$#\n"
        "};\n\n"
        "#^#EXTEND#$#\n"
        "#^#APPEND#$#\n"
        "#^#NS_END#$#\n";

    auto obj = genParseObj();
    util::GenReplacementMap repl = {
        {"GENERATED", CommsGenerator::commsFileGeneratedComment()},
        {"REPLACE", std::move(replaceCode)},
        {"MESSAGE_NAME", util::genDisplayName(obj.parseDisplayName(), obj.parseName())},
        {"INCLUDES", commsDefIncludesInternal()},
        {"CUSTOM_INCLUDES", m_customCode.m_inc},
        {"NS_BEGIN", comms::genNamespaceBeginFor(*this, gen)},
        {"NS_END", comms::genNamespaceEndFor(*this, gen)},
        {"CLASS_NAME", comms::genClassName(obj.parseName())},
        {"MESSAGE_HEADERFILE", comms::genRelHeaderPathFor(*this, gen)},
        {"OPTIONS", comms::genScopeForOptions(strings::genDefaultOptionsClassStr(), gen)},
        {"FIELDS_DEF", commsDefFieldsCodeInternal()},
        {"FIELDS_LIST", commsDefFieldClassNamesListInternal()},
        {"DOC_DETAILS", commsDefDocDetailsInternal()},
        {"DEPRECATED", commsDefDeprecatedDocInternal()},
        {"BASE", commsDefBaseClassInternal()},
        {"PUBLIC", commsDefPublicInternal()},
        {"PROTECTED", commsDefProtectedInternal()},
        {"PRIVATE", commsDefPrivateInternal()},
        {"EXTEND", m_extraCustomCode.m_extend},
        {"APPEND", m_customCode.m_append}
    };

    if (m_extraCustomCode.m_hasExtend) {
        repl["SUFFIX"] = strings::genOrigSuffixStr();
    }

    return writeFunc(genFilePath, util::genProcessTemplate(Templ, repl, true));
}

std::string CommsMessage::commsCommonIncludesInternal() const
{
    util::GenStringsList includes;
    for (auto* commsField : m_commsFields) {
        assert(commsField != nullptr);

        auto fIncludes = commsField->commsCommonIncludes();
        includes.reserve(includes.size() + fIncludes.size());
        std::move(fIncludes.begin(), fIncludes.end(), std::back_inserter(includes));
    }
    comms::genPrepareIncludeStatement(includes);
    return util::genStrListToString(includes, "\n", "\n");
}

std::string CommsMessage::commsCommonBodyInternal() const
{
    // Body contains only name for now
    return commsCommonNameFuncInternal();
}

std::string CommsMessage::commsCommonNameFuncInternal() const
{
    static const std::string Templ =
        "/// @brief Name of the @ref #^#SCOPE#$# message.\n"
        "static const char* name()\n"
        "{\n"
        "    return \"#^#NAME#$#\";\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"SCOPE", comms::genScopeFor(*this, genGenerator())},
        {"NAME", util::genDisplayName(genParseObj().parseDisplayName(), genParseObj().parseName())}
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsCommonFieldsCodeInternal() const
{
    static const std::string Templ =
        "/// @brief Common types and functions for fields of \n"
        "///     @ref #^#SCOPE#$# message.\n"
        "/// @see #^#SCOPE#$#Fields\n"
        "struct #^#NAME#$#FieldsCommon\n"
        "{\n"
        "    #^#FIELDS_BODY#$#\n"
        "};\n";

    util::GenStringsList fields;
    for (auto* cField : m_commsFields) {
        assert(cField != nullptr);
        auto def = cField->commsCommonCode();
        if (def.empty()) {
            continue;
        }

        fields.push_back(std::move(def));
    }

    if (fields.empty()) {
        return strings::genEmptyString();
    }

    util::GenReplacementMap repl = {
        {"SCOPE", comms::genScopeFor(*this, genGenerator())},
        {"NAME", comms::genClassName(genParseObj().parseName())},
        {"FIELDS_BODY", util::genStrListToString(fields, "\n", strings::genEmptyString())}
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefIncludesInternal() const
{
    auto& gen = genGenerator();
    util::GenStringsList includes = {
        "<tuple>",
        "comms/MessageBase.h",
        comms::genRelHeaderForOptions(strings::genDefaultOptionsStr(), gen),
        comms::genRelCommonHeaderPathFor(*this, gen),
    };

    for (auto* commsField : m_commsFields) {
        assert(commsField != nullptr);

        auto fIncludes = commsField->commsDefIncludes();
        includes.reserve(includes.size() + fIncludes.size());
        std::move(fIncludes.begin(), fIncludes.end(), std::back_inserter(includes));
    }
    comms::genPrepareIncludeStatement(includes);
    return util::genStrListToString(includes, "\n", "\n");
}

std::string CommsMessage::commsDefConstructInternal() const
{
    if (m_extraCustomCode.m_hasConstruct) {
        return m_extraCustomCode.m_construct;
    }

    static const std::string Templ =
        "#^#DOC#$#\n"
        "#^#CLASS_NAME#$##^#SUFFIX#$#()\n"
        "{\n"
        "    #^#CODE#$#\n"
        "}\n"
        "#^#CUSTOM#$#\n";

    if (m_customCode.m_hasConstructBody) {
        util::GenReplacementMap repl = {
            {"CLASS_NAME", comms::genClassName(genParseObj().parseName())},
            {"CODE", m_customCode.m_constructBody},
            {"CUSTOM", m_extraCustomCode.m_construct},
        };

        if (m_extraCustomCode.m_hasExtend) {
            repl["SUFFIX"] = strings::genOrigSuffixStr();
        }

        return util::genProcessTemplate(Templ, repl);
    }

    if (m_internalConstruct.empty()) {
        return m_extraCustomCode.m_construct + m_customCode.m_constructBody;
    }

    util::GenReplacementMap repl = {
        {"CLASS_NAME", comms::genClassName(genParseObj().parseName())},
        {"CODE", m_internalConstruct},
        {"CUSTOM", m_extraCustomCode.m_construct + m_customCode.m_constructBody},
    };

    if (m_extraCustomCode.m_hasExtend) {
        repl["SUFFIX"] = strings::genOrigSuffixStr();
    }
    else {
        repl["DOC"] = "/// @brief Default constructor.";
    }

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefFieldsCodeInternal() const
{
    util::GenStringsList fields;
    for (auto* commsField : m_commsFields) {
        assert(commsField != nullptr);
        fields.push_back(commsField->commsDefCode());
    }
    return util::genStrListToString(fields, "\n", "");
}

std::string CommsMessage::commsDefFieldClassNamesListInternal() const
{
    util::GenStringsList names;
    for (auto& fPtr : genFields()) {
        assert(fPtr);
        names.push_back(comms::genClassName(fPtr->genParseObj().parseName()));
    }
    return util::genStrListToString(names, ",\n", "");
}

std::string CommsMessage::commsDefDocDetailsInternal() const
{
    auto desc = util::genStrMakeMultiline(genParseObj().parseDescription());
    if (!desc.empty()) {
        static const std::string DocPrefix = strings::genDoxygenPrefixStr();
        desc.insert(desc.begin(), DocPrefix.begin(), DocPrefix.end());
        static const std::string DocNewLineRepl("\n" + DocPrefix);
        desc = util::genStrReplace(desc, "\n", DocNewLineRepl);
        desc += " @n";
    }
    return desc;
}

std::string CommsMessage::commsDefDeprecatedDocInternal() const
{
    auto deprecatedVer = genParseObj().parseDeprecatedSince();
    if (!genGenerator().genIsElementDeprecated(deprecatedVer)) {
        return strings::genEmptyString();
    }

    return "/// @deprecated Since version " + std::to_string(deprecatedVer) + '.';
}

std::string CommsMessage::commsDefBaseClassInternal() const
{
    static const std::string Templ =
        "comms::MessageBase<\n"
        "    TMsgBase,\n"
        "    #^#CUSTOMIZATION_OPT#$#\n"
        "    comms::option::def::StaticNumIdImpl<#^#MESSAGE_ID#$#>,\n"
        "    comms::option::def::FieldsImpl<typename #^#CLASS_NAME#$#Fields<TOpt>::All>,\n"
        "    comms::option::def::MsgType<#^#CLASS_NAME#$##^#ORIG#$#<TMsgBase, TOpt> >,\n"
        "    comms::option::def::HasName#^#COMMA#$#\n"
        "    #^#EXTRA_OPTIONS#$#\n"
        ">";

    util::GenReplacementMap repl = {
        {"CUSTOMIZATION_OPT", commsDefCustomizationOptInternal()},
        {"MESSAGE_ID", util::genNumToStringWithHexComment(genParseObj().parseId())},
        {"CLASS_NAME", comms::genClassName(genParseObj().parseName())},
        {"EXTRA_OPTIONS", commsDefExtraOptionsInternal()},
    };

    if (!repl["EXTRA_OPTIONS"].empty()) {
        repl["COMMA"] = ",";
    }

    if (m_extraCustomCode.m_hasExtend) {
        repl["ORIG"] = strings::genOrigSuffixStr();
    }

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefCustomizationOptInternal() const
{
    std::string result;
    if (commsIsCustomizableInternal()) {
        auto& gen = static_cast<const CommsGenerator&>(genGenerator());
        result = "typename TOpt::" + comms::genScopeFor(*this, genGenerator(), gen.commsHasMainNamespaceInOptions(), true) + ",";
    }
    return result;
}

std::string CommsMessage::commsDefExtraOptionsInternal() const
{
    util::GenStringsList opts;

    // Messages don't need / support comms::option::def::HasCustomRead option

    bool hasGeneratedRefresh =
        std::any_of(
            m_bundledRefreshCodes.begin(), m_bundledRefreshCodes.end(),
            [](const std::string& code)
            {
                return !code.empty();
            });

    if (m_customCode.m_hasRefresh || hasGeneratedRefresh) {
        util::genAddToStrList("comms::option::def::HasCustomRefresh", opts);
    }

    auto obj = genParseObj();
    if (obj.parseIsFailOnInvalid()) {
        util::genAddToStrList("comms::option::def::FailOnInvalid<>", opts);
    }

    if (obj.parseReadAlign() != 0U) {
        util::genAddToStrList("comms::option::def::ReadAlign<" + std::to_string(obj.parseReadAlign()) + '>', opts);
    }

    if (obj.parseWritePadAlign() != 0U) {
        static const std::string TrueComment = " /* Pad is in length */";
        static const std::string FalseComment = " /* Pad is NOT in length */";
        auto* comment = &FalseComment;
        auto padInLength = obj.parseWritePadInLength();
        if (padInLength) {
            comment = &TrueComment;
        }

        auto params = std::to_string(obj.parseWritePadAlign()) + ", " + util::genBoolToString(padInLength) + *comment;
        util::genAddToStrList("comms::option::def::WritePadAlign<" + params + '>', opts);
    }

    return util::genStrListToString(opts, ",\n", "");
}

std::string CommsMessage::commsDefPublicInternal() const
{
    static const std::string Templ =
        "public:\n"
        "    #^#CONSTRUCT#$#\n"
        "    #^#ACCESS#$#\n"
        "    #^#ALIASES#$#\n"
        "    #^#LENGTH_CHECK#$#\n"
        "    #^#EXTRA#$#\n"
        "    #^#NAME#$#\n"
        "    #^#READ#$#\n"
        "    #^#WRITE#$#\n"
        "    #^#LENGTH#$#\n"
        "    #^#VALID#$#\n"
        "    #^#REFRESH#$#\n"
    ;

    auto inputCodePrefix = comms::genInputCodeAbsPathFor(*this, genGenerator());
    util::GenReplacementMap repl = {
        {"CONSTRUCT", commsDefConstructInternal()},
        {"ACCESS", commsDefFieldsAccessInternal()},
        {"ALIASES", commsDefFieldsAliasesInternal()},
        {"LENGTH_CHECK", commsDefLengthCheckInternal()},
        {"EXTRA", m_customCode.m_public},
        {"NAME", commsDefNameFuncInternal()},
        {"READ", commsDefReadFuncInternal()},
        {"WRITE", m_customCode.m_write},
        {"LENGTH", m_customCode.m_length},
        {"VALID", commsDefValidFuncInternal()},
        {"REFRESH", commsDefRefreshFuncInternal()},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefProtectedInternal() const
{
    if (m_customCode.m_protected.empty()) {
        return strings::genEmptyString();
    }

    static const std::string Templ =
        "protected:\n"
        "    #^#CUSTOM#$#\n"
    ;

    util::GenReplacementMap repl = {
        {"CUSTOM", m_customCode.m_protected}
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefPrivateInternal() const
{
    assert(m_bundledReadPrepareCodes.size() == m_commsFields.size());
    assert(m_bundledRefreshCodes.size() == m_commsFields.size());
    util::GenStringsList reads;
    util::GenStringsList refreshes;
    for (auto idx = 0U; idx < m_commsFields.size(); ++idx) {
        auto& readCode = m_bundledReadPrepareCodes[idx];
        auto& refreshCode = m_bundledRefreshCodes[idx];

        if (readCode.empty() && refreshCode.empty()) {
            continue;
        }

        auto accName = comms::genAccessName(m_commsFields[idx]->commsGenField().genParseObj().parseName());

        if (!readCode.empty()) {
            static const std::string Templ =
                "void readPrepare_#^#ACC_NAME#$#()\n"
                "{\n"
                "    #^#CODE#$#\n"
                "}\n";

            util::GenReplacementMap repl = {
                {"ACC_NAME", accName},
                {"CODE", readCode}
            };

            reads.push_back(util::genProcessTemplate(Templ, repl));
        }

        if (!refreshCode.empty()) {
            static const std::string Templ =
                "bool refresh_#^#ACC_NAME#$#()\n"
                "{\n"
                "    #^#CODE#$#\n"
                "}\n";

            util::GenReplacementMap repl = {
                {"ACC_NAME", accName},
                {"CODE", refreshCode}
            };

            refreshes.push_back(util::genProcessTemplate(Templ, repl));
        }
    }

    bool hasPrivateConstruct =
        (!m_internalConstruct.empty()) && (m_extraCustomCode.m_hasConstruct || m_customCode.m_hasConstructBody);

    if (reads.empty() && refreshes.empty() && m_customCode.m_private.empty() && (!hasPrivateConstruct)) {
        return strings::genEmptyString();
    }

    static const std::string Templ =
        "private:\n"
        "    #^#CONSTRUCT#$#\n"
        "    #^#READS#$#\n"
        "    #^#REFRESHES#$#\n"
        "    #^#CUSTOM#$#\n"
    ;

    util::GenReplacementMap repl = {
        {"READS", util::genStrListToString(reads, "\n", "")},
        {"REFRESHES", util::genStrListToString(refreshes, "\n", "")},
        {"CUSTOM", m_customCode.m_private}
    };

    if (hasPrivateConstruct) {
        repl["CONSTRUCT"] = commsDefPrivateConstructInternal();
    }

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefFieldsAccessInternal() const
{
    if (m_commsFields.empty()) {
        return strings::genEmptyString();
    }

    static const std::string Templ =
        "/// @brief Provide names and allow access to internal fields.\n"
        "/// @details See definition of @b COMMS_MSG_FIELDS_NAMES macro\n"
        "///     related to @b comms::MessageBase class from COMMS library\n"
        "///     for details.\n"
        "///\n"
        "///     The generated values, types and functions are:\n"
        "#^#DOC#$#\n"
        "COMMS_MSG_FIELDS_NAMES(\n"
        "    #^#NAMES#$#\n"
        ");\n"
        ;

    util::GenStringsList docs;
    util::GenStringsList names;

    auto msgClassName = comms::genClassName(genParseObj().parseName());
    for (auto& fPtr : genFields()) {
        assert(fPtr);
        auto& name = fPtr->genParseObj().parseName();
        auto accName = comms::genAccessName(name);
        auto className = comms::genClassName(name);

        static const std::string DocPrefix = strings::genDoxygenPrefixStr() + strings::genIndentStr();
        auto doc =
            DocPrefix + "@li @b FieldIdx_" + accName + " index, @b Field_" + accName +
            " type and @b field_" + accName + "() access fuction\n" +
            DocPrefix + strings::genIndentStr() + "for @ref " +
            msgClassName + strings::genFieldsSuffixStr() + "::" + className + " field.";

        names.push_back(accName);
        docs.push_back(std::move(doc));
    }

    util::GenReplacementMap repl = {
        {"DOC", util::genStrListToString(docs, "\n", "")},
        {"NAMES", util::genStrListToString(names, ",\n", "")},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefFieldsAliasesInternal() const
{
    auto aliases = genParseObj().parseAliases();
    if (aliases.empty()) {
        return strings::genEmptyString();
    }

    util::GenStringsList result;
    for (auto& a : aliases) {
        static const std::string Templ =
            "/// @brief Alias to a member field.\n"
            "/// @details\n"
            "#^#ALIAS_DESC#$#\n"
            "///     Generates field access alias function(s):\n"
            "///     @b field_#^#ALIAS_NAME#$#() -> <b>field_#^#ALIASED_FIELD_DOC#$#</b>\n"
            "COMMS_MSG_FIELD_ALIAS(#^#ALIAS_NAME#$#, #^#ALIASED_FIELD#$#);\n";

        auto& fieldName = a.parseFieldName();
        auto fieldSubNames = util::genStrSplitByAnyChar(fieldName, ".");
        for (auto& n : fieldSubNames) {
            n = comms::genAccessName(n);
        }

        auto desc = util::genStrMakeMultiline(a.parseDescription());
        if (!desc.empty()) {
            desc = strings::genDoxygenPrefixStr() + strings::genIndentStr() + desc + " @n";
            desc = util::genStrReplace(desc, "\n", "\n" + strings::genDoxygenPrefixStr() + strings::genIndentStr());
        }

        util::GenReplacementMap repl = {
            {"ALIAS_DESC", std::move(desc)},
            {"ALIAS_NAME", comms::genAccessName(a.parseName())},
            {"ALIASED_FIELD_DOC", util::genStrListToString(fieldSubNames, "().field_", "()")},
            {"ALIASED_FIELD", util::genStrListToString(fieldSubNames, ", ", "")}
        };

        result.push_back(util::genProcessTemplate(Templ, repl));
    }

    return util::genStrListToString(result, "\n", "");
}

std::string CommsMessage::commsDefLengthCheckInternal() const
{
    bool hasCustomLength =
        std::any_of(
            m_commsFields.begin(), m_commsFields.end(),
            [](auto* f)
            {
                return f->commsHasCustomLength();
            });

    if (hasCustomLength) {
        return strings::genEmptyString();
    }

    static const std::string Templ =
        "// Compile time check for serialisation length.\n"
        "static const std::size_t MsgMinLen = Base::doMinLength();\n"
        "#^#MAX_LEN#$#\n"
        "static_assert(MsgMinLen == #^#MIN_LEN_VAL#$#, \"Unexpected min serialisation length\");\n"
        "#^#MAX_LEN_ASSERT#$#\n"
    ;

    auto minLength =
        std::accumulate(
            m_commsFields.begin(), m_commsFields.end(), std::size_t(0),
            [](std::size_t soFar, auto* f)
            {
                return comms::genAddLength(soFar, f->commsMinLength());
            });
    auto maxLength =
        std::accumulate(
            m_commsFields.begin(), m_commsFields.end(), std::size_t(0),
            [](std::size_t soFar, auto* f)
            {
                return comms::genAddLength(soFar, f->commsMaxLength());
            });

    util::GenReplacementMap repl = {
        {"MIN_LEN_VAL", util::genNumToString(minLength)},
    };

    if (maxLength != comms::genMaxPossibleLength()) {
        repl.insert({
            {"MAX_LEN", "static const std::size_t MsgMaxLen = Base::doMaxLength();"},
            {"MAX_LEN_ASSERT", "static_assert(MsgMaxLen == " + util::genNumToString(maxLength) + ", \"Unexpected max serialisation length\");"}
        });
    }

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefNameFuncInternal() const
{
    std::string origCode;
    if (commsHasOrigCodeInternal(genParseObj().parseNameOverride())) {
        static const std::string Templ =
            "/// @brief Name of the message.\n"
            "static const char* doName#^#ORIG#$#()\n"
            "{\n"
            "    return #^#SCOPE#$#::name();\n"
            "}\n";

        util::GenReplacementMap repl = {
            {"SCOPE", comms::genCommonScopeFor(*this, genGenerator())},
        };

        if (m_customCode.m_hasName) {
            repl["ORIG"] = strings::genOrigSuffixStr();
        }

        origCode = util::genProcessTemplate(Templ, repl);
    }

    static const std::string Templ =
       "#^#ORIG#$#\n"
       "#^#CUSTOM#$#\n"
    ;

    util::GenReplacementMap repl = {
        {"ORIG", std::move(origCode)},
        {"CUSTOM", m_customCode.m_name},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefReadFuncInternal() const
{
    std::string origCode;
    do {
        if (!commsHasOrigCodeInternal(genParseObj().parseReadOverride())) {
            break;
        }

        auto readCond = commsDefReadConditionsCodeInternal();

        util::GenStringsList reads;
        assert(m_bundledReadPrepareCodes.size() == m_commsFields.size());
        int prevIdx = -1;

        static const std::string EsCheckStr =
            "if (es != comms::ErrorStatus::Success) {\n"
            "    break;\n"
            "}\n";

        for (auto idx = 0U; idx < m_commsFields.size(); ++idx) {
            if (m_bundledReadPrepareCodes[idx].empty()) {
                continue;
            }

            auto accName = comms::genAccessName(m_commsFields[idx]->commsGenField().genParseObj().parseName());
            auto prepStr = "readPrepare_" + accName + "();\n";
            if (idx == 0U) {
                reads.push_back(std::move(prepStr));
                continue;
            }

            if (prevIdx < 0) {
                auto str =
                    "es = Base::template doReadUntilAndUpdateLen<FieldIdx_" + accName + ">(iter, len);\n" +
                    EsCheckStr + '\n' +
                    prepStr;
                reads.push_back(std::move(str));
                prevIdx = idx;
                continue;
            }

            auto prevAcc = comms::genAccessName(m_commsFields[prevIdx]->commsGenField().genParseObj().parseName());
            auto str =
                "es = Base::template doReadFromUntilAndUpdateLen<FieldIdx_" + prevAcc + ", FieldIdx_" + accName + ">(iter, len);\n" +
                EsCheckStr + '\n' +
                prepStr;
            reads.push_back(std::move(str));
            prevIdx = idx;
        }

        if (readCond.empty() && reads.empty()) {
            break;
        }

        std::string readsCode;
        if (!reads.empty()) {
            if (prevIdx < 0) {
                // Only the first element has readPrepare()
                reads.push_back("es = Base::doRead(iter, len);\n");
            }
            else {
                auto prevAcc = comms::genAccessName(m_commsFields[prevIdx]->commsGenField().genParseObj().parseName());
                reads.push_back("es = Base::template doReadFrom<FieldIdx_" + prevAcc + ">(iter, len);\n");
            }

            static const std::string ReadsTempl =
                "#^#UPDATE_VERSION#$#\n"
                "auto es = comms::ErrorStatus::Success;\n"
                "do {\n"
                "    #^#READS#$#\n"
                "} while (false);\n\n"
                "#^#FAIL_ON_INVALID#$#\n"
                "return es;\n";

            util::GenReplacementMap readsRepl = {
                {"READS", util::genStrListToString(reads, "\n", "")},
                {"UPDATE_VERSION", genGenerator().genSchemaOf(*this).genVersionDependentCode() ? "Base::doFieldsVersionUpdate();" : strings::genEmptyString()},
            };

            if (genParseObj().parseIsFailOnInvalid()) {
                static const std::string FailOnInvalidTempl =
                    "if (!#^#VALID_PREFIX#$#doValid()) {\n"
                    "    es = comms::ErrorStatus::InvalidMsgData;\n"
                    "}\n";

                util::GenReplacementMap failOnInvalidRepl;

                bool hasGeneratedValid = commsDefValidFuncInternal().empty();
                if (hasGeneratedValid) {
                    failOnInvalidRepl["VALID_PREFIX"] = "Base::";
                }

                readsRepl["FAIL_ON_INVALID"] = util::genProcessTemplate(FailOnInvalidTempl, failOnInvalidRepl);
            }

            readsCode = util::genProcessTemplate(ReadsTempl, readsRepl);
        }
        else {
            readsCode = "return Base::doRead(iter, len);\n";
        }

        if (readCond.empty() && readsCode.empty()) {
            break;
        }

        static const std::string Templ =
            "/// @brief Generated read functionality.\n"
            "template <typename TIter>\n"
            "comms::ErrorStatus doRead#^#ORIG#$#(TIter& iter, std::size_t len)\n"
            "{\n"
            "    #^#READ_COND#$#\n"
            "    #^#READS#$#\n"
            "}\n"
            ;

        util::GenReplacementMap repl = {
            {"READ_COND", std::move(readCond)},
            {"READS", std::move(readsCode)},
        };

        if (m_customCode.m_hasRead) {
            repl["ORIG"] = strings::genOrigSuffixStr();
        }

        origCode = util::genProcessTemplate(Templ, repl);
    } while (false);

    static const std::string Templ =
       "#^#ORIG#$#\n"
       "#^#CUSTOM#$#\n"
    ;

    util::GenReplacementMap repl = {
        {"ORIG", std::move(origCode)},
        {"CUSTOM", m_customCode.m_read},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefRefreshFuncInternal() const
{
    std::string origCode;
    do {
        if (!commsHasOrigCodeInternal(genParseObj().parseRefreshOverride())) {
            break;
        }

        assert(m_commsFields.size() == m_bundledRefreshCodes.size());
        util::GenStringsList fields;
        for (auto idx = 0U; idx < m_commsFields.size(); ++idx) {
            auto& code = m_bundledRefreshCodes[idx];
            if (code.empty()) {
                continue;
            }

            auto accName = comms::genAccessName(m_commsFields[idx]->commsGenField().genParseObj().parseName());
            fields.push_back("updated = refresh_" + accName + "() || updated;");
        }

        if (fields.empty()) {
            break;
        }

        static const std::string Templ =
            "/// @brief Generated refresh functionality.\n"
            "bool doRefresh#^#ORIG#$#()\n"
            "{\n"
            "   bool updated = Base::doRefresh();\n"
            "   #^#FIELDS#$#\n"
            "   return updated;\n"
            "}\n";

        util::GenReplacementMap repl = {
            {"FIELDS", util::genStrListToString(fields, "\n", "")},
        };

        if (m_customCode.m_hasRefresh) {
            repl["ORIG"] = strings::genOrigSuffixStr();
        }

        origCode = util::genProcessTemplate(Templ, repl);
    } while (false);

    static const std::string Templ =
       "#^#ORIG#$#\n"
       "#^#CUSTOM#$#\n"
    ;

    util::GenReplacementMap repl = {
        {"ORIG", std::move(origCode)},
        {"CUSTOM", m_customCode.m_refresh},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefPrivateConstructInternal() const
{
    if (m_internalConstruct.empty()) {
        return strings::genEmptyString();
    }

    if (m_extraCustomCode.m_hasConstruct || m_customCode.m_hasConstructBody) {
        // The construct code is already in the constructor
        return strings::genEmptyString();
    }

    static const std::string Templ =
        "void constructOrig()\n"
        "{\n"
        "    #^#CODE#$#\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"CODE", m_internalConstruct}
    };

    return util::genProcessTemplate(Templ, repl);
}

bool CommsMessage::commsIsCustomizableInternal() const
{
    auto& gen = static_cast<const CommsGenerator&>(genGenerator());
    auto level = gen.commsGetCustomizationLevel();
    if (level == CommsGenerator::CommsCustomizationLevel::Full) {
        return true;
    }

    if (genParseObj().parseIsCustomizable()) {
        return true;
    }

    if (level == CommsGenerator::CommsCustomizationLevel::None) {
        return false;
    }

    return genParseObj().parseSender() != commsdsl::parse::ParseMessage::ParseSender::Both;
}

std::string CommsMessage::commsCustomizationOptionsInternal(
    CommsFieldOptsFunc fieldOptsFunc,
    CommsExtraMessageOptsFunc extraMessageOptsFunc,
    bool hasBase) const
{
    util::GenStringsList fieldOpts;
    if (fieldOptsFunc != nullptr) {
        for (auto* f : m_commsFields) {
            auto str = (f->*fieldOptsFunc)();
            if (!str.empty()) {
                fieldOpts.push_back(std::move(str));
            }
        }
    }

    util::GenStringsList elems;
    if (!fieldOpts.empty()) {
        static const std::string Templ =
            "/// @brief Extra options for fields of\n"
            "///     @ref #^#SCOPE#$# message.\n"
            "struct #^#NAME#$##^#SUFFIX#$##^#EXT#$#\n"
            "{\n"
            "    #^#BODY#$#\n"
            "};\n";

        util::GenReplacementMap repl = {
            {"NAME", comms::genClassName(genParseObj().parseName())},
            {"SUFFIX", strings::genFieldsSuffixStr()},
            {"SCOPE", comms::genScopeFor(*this, genGenerator())},
            {"BODY", util::genStrListToString(fieldOpts, "\n", "")}
        };

        if (hasBase) {
            auto& commsGen = static_cast<const CommsGenerator&>(genGenerator());
            bool hasMainNs = commsGen.commsHasMainNamespaceInOptions();
            repl["EXT"] = " : public TBase::" + comms::genScopeFor(*this, genGenerator(), hasMainNs) + strings::genFieldsSuffixStr();
        }

        elems.push_back(util::genProcessTemplate(Templ, repl));
    }

    do {
        if (!commsIsCustomizableInternal()) {
            break;
        }

        GenStringsList extraOpts;
        if (extraMessageOptsFunc != nullptr) {
            extraOpts = (this->*extraMessageOptsFunc)();
        }

        if (extraOpts.empty() && hasBase) {
            break;
        }

        if (extraOpts.empty() && (!hasBase)) {
            extraOpts.push_back("comms::option::app::EmptyOption");
        }

        if ((!extraOpts.empty()) && (hasBase)) {
            auto& commsGen = static_cast<const CommsGenerator&>(genGenerator());
            bool hasMainNs = commsGen.commsHasMainNamespaceInOptions();
            extraOpts.push_back("typename TBase::" + comms::genScopeFor(*this, genGenerator(), hasMainNs));
        }

        auto docStr =
            "/// @brief Extra options for @ref " +
            comms::genScopeFor(*this, genGenerator()) + " message.";
        docStr = util::genStrMakeMultiline(docStr, 40);
        docStr = util::genStrReplace(docStr, "\n", "\n" + strings::genDoxygenPrefixStr() + strings::genIndentStr());

        util::GenReplacementMap repl = {
            {"DOC", std::move(docStr)},
            {"NAME", comms::genClassName(genParseObj().parseName())},
        };

        assert(!extraOpts.empty());
        if (extraOpts.size() == 1U) {
            static const std::string Templ =
                "#^#DOC#$#\n"
                "using #^#NAME#$# = #^#OPT#$#;\n";

            repl["OPT"] = extraOpts.front();
            elems.push_back(util::genProcessTemplate(Templ, repl));
            break;
        }

        static const std::string Templ =
            "#^#DOC#$#\n"
            "using #^#NAME#$# =\n"
            "    std::tuple<\n"
            "        #^#OPTS#$#\n"
            "    >;\n";

        repl["OPTS"] = util::genStrListToString(extraOpts, ",\n", "");
        elems.push_back(util::genProcessTemplate(Templ, repl));

    } while (false);
    return util::genStrListToString(elems, "\n", "");
}

std::string CommsMessage::commsDefReadConditionsCodeInternal() const
{
    auto readCond = genParseObj().parseReadCond();
    if (!readCond.parseValid()) {
        return strings::genEmptyString();
    }

    auto& gen = CommsGenerator::commsCast(genGenerator());
    auto str =
        CommsOptionalField::commsDslCondToString(gen, CommsFieldsList(), readCond, true);

    if (str.empty()) {
        return strings::genEmptyString();
    }

    static const std::string Templ =
        "bool validRead =\n"
        "    #^#CODE#$#;\n\n"
        "if (!validRead) {\n"
        "    return comms::ErrorStatus::InvalidMsgData;\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"CODE", std::move(str)},
    };

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefOrigValidCodeInternal() const
{
    auto obj = genParseObj();

    if ((m_customCode.m_hasValid) && (!commsHasOrigCodeInternal(obj.parseValidOverride()))) {
        return strings::genEmptyString();
    }

    auto cond = obj.parseValidCond();
    if (!cond.parseValid()) {
        return strings::genEmptyString();
    }

    auto& gen = CommsGenerator::commsCast(genGenerator());
    auto str =
        CommsOptionalField::commsDslCondToString(gen, m_commsFields, cond, true);

    if (str.empty()) {
        return strings::genEmptyString();
    }

    static const std::string Templ =
        "// Generated validity check functionality\n"
        "bool doValid#^#SUFFIX#$#() const\n"
        "{\n"
        "    if (!Base::doValid()) {\n"
        "        return false;\n"
        "    }\n\n"
        "    return\n"
        "        #^#CODE#$#;\n"
        "}\n";

    util::GenReplacementMap repl = {
        {"CODE", std::move(str)},
    };

    if (m_customCode.m_hasValid) {
        repl["SUFFIX"] = strings::genOrigSuffixStr();
    }

    return util::genProcessTemplate(Templ, repl);
}

std::string CommsMessage::commsDefValidFuncInternal() const
{
    auto orig = commsDefOrigValidCodeInternal();

    static const std::string Templ =
        "#^#ORIG#$#\n"
        "#^#CUSTOM#$#\n";

    util::GenReplacementMap repl = {
        {"ORIG", std::move(orig)},
        {"CUSTOM", m_customCode.m_valid}
    };

    return util::genProcessTemplate(Templ, repl);
}

CommsMessage::GenStringsList CommsMessage::commsClientExtraCustomizationOptionsInternal() const
{
    auto sender = genParseObj().parseSender();
    if (sender == commsdsl::parse::ParseMessage::ParseSender::Both) {
        return GenStringsList();
    }

    if (sender == commsdsl::parse::ParseMessage::ParseSender::Client) {
        return GenStringsList{
            "comms::option::app::NoReadImpl",
            "comms::option::app::NoDispatchImpl"
        };
    }

    assert (sender == commsdsl::parse::ParseMessage::ParseSender::Server);
    return GenStringsList{
        "comms::option::app::NoWriteImpl",
        "comms::option::app::NoRefreshImpl"
    };
}

CommsMessage::GenStringsList CommsMessage::commsServerExtraCustomizationOptionsInternal() const
{
    auto sender = genParseObj().parseSender();
    if (sender == commsdsl::parse::ParseMessage::ParseSender::Both) {
        return GenStringsList();
    }

    if (sender == commsdsl::parse::ParseMessage::ParseSender::Client) {
        return GenStringsList{
            "comms::option::app::NoWriteImpl",
            "comms::option::app::NoRefreshImpl"
        };
    }

    assert (sender == commsdsl::parse::ParseMessage::ParseSender::Server);
    return GenStringsList{
        "comms::option::app::NoReadImpl",
        "comms::option::app::NoDispatchImpl"
    };
}

void CommsMessage::commsPrepareConstructCodeInternal()
{
    auto cond = genParseObj().parseConstruct();
    if (!cond.parseValid()) {
        return;
    }

    GenStringsList code;
    commsUpdateConstructCodeInternal(CommsGenerator::commsCast(genGenerator()), cond, code);

    if (code.empty()) {
        return;
    }

    m_internalConstruct = util::genStrListToString(code, "", "");
}

} // namespace commsdsl2comms
