/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2025 Huawei Technologies Co.,Ltd.
 *
 * MindStudio is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 * ------------------------------------------------------------------------- */


#ifndef __UTILS_ENVIRONMENT_H__
#define __UTILS_ENVIRONMENT_H__
#include <string>
#include <map>
#include <vector>
void JoinWithSystemEnv(std::map<std::string, std::string> envs, std::vector<std::string> &outEnv, bool combineMode);
void RemoveEnvByKey(std::vector<std::string> &envs, const std::string &key);
bool GetAscendHomePath(std::string &ascendHomePath);
bool GetSocVersionFromEnvVar(std::string &socVersion);
#endif // __UTILS_ENVIRONMENT_H__
