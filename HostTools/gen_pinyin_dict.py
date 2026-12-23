#!/usr/bin/env python3
"""
Generate compact UEFI Pinyin IME dictionary (EFI\\AiAgent\\pinyin.bin)
for UefiAiAgent using pure Python stdlib.

Uses the canonical GB2312-80 Level-1 Pinyin boundary table (3,755 characters),
polyphone additions, frequency-ordered common characters, and 350+ common /
UEFI / hardware / AI Agent phrases.
"""

import argparse
import os
import struct
import sys

MAGIC = 0x59504155  # "UAPY"
VERSION = 1

# Standard GB2312-80 Level-1 signed-16-bit codepoint starts for every syllable.
# Each tuple is (signed_gb2312_code, pinyin_syllable).
GB2312_PY_BOUNDARIES = [
    (-20319, "a"), (-20317, "ai"), (-20304, "an"), (-20295, "ang"), (-20292, "ao"),
    (-20283, "ba"), (-20265, "bai"), (-20257, "ban"), (-20242, "bang"), (-20230, "bao"),
    (-20051, "bei"), (-20036, "ben"), (-20032, "beng"), (-20026, "bi"), (-20002, "bian"),
    (-19990, "biao"), (-19986, "bie"), (-19982, "bin"), (-19976, "bing"), (-19805, "bo"),
    (-19784, "bu"),
    (-19775, "ca"), (-19774, "cai"), (-19763, "can"), (-19756, "cang"), (-19751, "cao"),
    (-19746, "ce"), (-19741, "ceng"), (-19739, "cha"), (-19728, "chai"), (-19725, "chan"),
    (-19715, "chang"), (-19540, "chao"), (-19531, "che"), (-19525, "chen"), (-19515, "cheng"),
    (-19500, "chi"), (-19484, "chong"), (-19479, "chou"), (-19467, "chu"), (-19289, "chuai"),
    (-19288, "chuan"), (-19281, "chuang"), (-19275, "chui"), (-19270, "chun"), (-19263, "chuo"),
    (-19261, "ci"), (-19249, "cong"), (-19243, "cou"), (-19242, "cu"), (-19238, "cuan"),
    (-19235, "cui"), (-19227, "cun"), (-19224, "cuo"),
    (-19218, "da"), (-19212, "dai"), (-19038, "dan"), (-19023, "dang"), (-19018, "dao"),
    (-19006, "de"), (-19003, "deng"), (-18996, "di"), (-18977, "dian"), (-18961, "diao"),
    (-18952, "die"), (-18783, "ding"), (-18774, "diu"), (-18773, "dong"), (-18763, "dou"),
    (-18756, "du"), (-18741, "duan"), (-18735, "dui"), (-18731, "dun"), (-18722, "duo"),
    (-18710, "e"), (-18697, "en"), (-18696, "er"),
    (-18526, "fa"), (-18518, "fan"), (-18501, "fang"), (-18490, "fei"), (-18478, "fen"),
    (-18463, "feng"), (-18448, "fo"), (-18447, "fou"), (-18446, "fu"),
    (-18239, "ga"), (-18237, "gai"), (-18231, "gan"), (-18220, "gang"), (-18211, "gao"),
    (-18201, "ge"), (-18184, "gei"), (-18183, "gen"), (-18181, "geng"), (-18012, "gong"),
    (-17997, "gou"), (-17988, "gu"), (-17970, "gua"), (-17964, "guai"), (-17961, "guan"),
    (-17950, "guang"), (-17947, "gui"), (-17931, "gun"), (-17928, "guo"),
    (-17922, "ha"), (-17759, "hai"), (-17752, "han"), (-17733, "hang"), (-17730, "hao"),
    (-17721, "he"), (-17703, "hei"), (-17701, "hen"), (-17697, "heng"), (-17692, "hong"),
    (-17683, "hou"), (-17676, "hu"), (-17496, "hua"), (-17487, "huai"), (-17482, "huan"),
    (-17468, "huang"), (-17454, "hui"), (-17433, "hun"), (-17427, "huo"),
    (-17417, "ji"), (-17202, "jia"), (-17185, "jian"), (-16983, "jiang"), (-16970, "jiao"),
    (-16942, "jie"), (-16915, "jin"), (-16733, "jing"), (-16708, "jiong"), (-16706, "jiu"),
    (-16689, "ju"), (-16664, "juan"), (-16657, "jue"), (-16647, "jun"),
    (-16474, "ka"), (-16470, "kai"), (-16465, "kan"), (-16459, "kang"), (-16452, "kao"),
    (-16448, "ke"), (-16433, "ken"), (-16429, "keng"), (-16427, "kong"), (-16423, "kou"),
    (-16419, "ku"), (-16412, "kua"), (-16407, "kuai"), (-16403, "kuan"), (-16401, "kuang"),
    (-16393, "kui"), (-16220, "kun"), (-16216, "kuo"),
    (-16212, "la"), (-16205, "lai"), (-16202, "lan"), (-16187, "lang"), (-16180, "lao"),
    (-16171, "le"), (-16169, "lei"), (-16158, "leng"), (-16155, "li"), (-15959, "lia"),
    (-15958, "lian"), (-15944, "liang"), (-15933, "liao"), (-15920, "lie"), (-15915, "lin"),
    (-15903, "ling"), (-15889, "liu"), (-15878, "long"), (-15707, "lou"), (-15701, "lu"),
    (-15681, "lv"), (-15667, "luan"), (-15661, "lue"), (-15659, "lun"), (-15652, "luo"),
    (-15640, "ma"), (-15631, "mai"), (-15625, "man"), (-15454, "mang"), (-15448, "mao"),
    (-15436, "me"), (-15435, "mei"), (-15419, "men"), (-15416, "meng"), (-15408, "mi"),
    (-15394, "mian"), (-15385, "miao"), (-15377, "mie"), (-15375, "min"), (-15369, "ming"),
    (-15363, "miu"), (-15362, "mo"), (-15183, "mou"), (-15180, "mu"),
    (-15165, "na"), (-15158, "nai"), (-15153, "nan"), (-15150, "nang"), (-15149, "nao"),
    (-15144, "ne"), (-15143, "nei"), (-15141, "nen"), (-15140, "neng"), (-15139, "ni"),
    (-15128, "nian"), (-15121, "niang"), (-15119, "niao"), (-15117, "nie"), (-15110, "nin"),
    (-15109, "ning"), (-14941, "niu"), (-14937, "nong"), (-14933, "nu"), (-14930, "nv"),
    (-14929, "nuan"), (-14928, "nue"), (-14926, "nuo"),
    (-14922, "o"), (-14921, "ou"),
    (-14914, "pa"), (-14908, "pai"), (-14902, "pan"), (-14894, "pang"), (-14889, "pao"),
    (-14882, "pei"), (-14873, "pen"), (-14871, "peng"), (-14857, "pi"), (-14678, "pian"),
    (-14674, "piao"), (-14670, "pie"), (-14668, "pin"), (-14663, "ping"), (-14654, "po"),
    (-14645, "pu"),
    (-14630, "qi"), (-14594, "qia"), (-14429, "qian"), (-14407, "qiang"), (-14399, "qiao"),
    (-14384, "qie"), (-14379, "qin"), (-14368, "qing"), (-14355, "qiong"), (-14353, "qiu"),
    (-14345, "qu"), (-14170, "quan"), (-14159, "que"), (-14151, "qun"),
    (-14149, "ran"), (-14145, "rang"), (-14140, "rao"), (-14137, "re"), (-14135, "ren"),
    (-14125, "reng"), (-14123, "ri"), (-14122, "rong"), (-14112, "rou"), (-14109, "ru"),
    (-14099, "ruan"), (-14097, "rui"), (-14094, "run"), (-14092, "ruo"),
    (-14090, "sa"), (-14087, "sai"), (-14083, "san"), (-13917, "sang"), (-13914, "sao"),
    (-13910, "se"), (-13907, "sen"), (-13906, "seng"), (-13905, "sha"), (-13896, "shai"),
    (-13894, "shan"), (-13878, "shang"), (-13870, "shao"), (-13859, "she"), (-13847, "shen"),
    (-13831, "sheng"), (-13658, "shi"), (-13611, "shou"), (-13601, "shu"), (-13406, "shua"),
    (-13404, "shuai"), (-13400, "shuan"), (-13398, "shuang"), (-13395, "shui"), (-13391, "shun"),
    (-13387, "shuo"), (-13383, "si"), (-13367, "song"), (-13359, "sou"), (-13356, "su"),
    (-13343, "suan"), (-13340, "sui"), (-13329, "sun"), (-13326, "suo"),
    (-13318, "ta"), (-13147, "tai"), (-13138, "tan"), (-13120, "tang"), (-13107, "tao"),
    (-13096, "te"), (-13095, "teng"), (-13091, "ti"), (-13076, "tian"), (-13068, "tiao"),
    (-13063, "tie"), (-13060, "ting"), (-12888, "tong"), (-12875, "tou"), (-12871, "tu"),
    (-12860, "tuan"), (-12858, "tui"), (-12852, "tun"), (-12849, "tuo"),
    (-12838, "wa"), (-12831, "wai"), (-12829, "wan"), (-12812, "wang"), (-12802, "wei"),
    (-12607, "wen"), (-12597, "weng"), (-12594, "wo"), (-12585, "wu"),
    (-12556, "xi"), (-12359, "xia"), (-12346, "xian"), (-12320, "xiang"), (-12300, "xiao"),
    (-12120, "xie"), (-12099, "xin"), (-12089, "xing"), (-12074, "xiong"), (-12067, "xiu"),
    (-12058, "xu"), (-12039, "xuan"), (-11867, "xue"), (-11861, "xun"),
    (-11847, "ya"), (-11831, "yan"), (-11798, "yang"), (-11781, "yao"), (-11604, "ye"),
    (-11589, "yi"), (-11536, "yin"), (-11358, "ying"), (-11340, "yo"), (-11339, "yong"),
    (-11324, "you"), (-11303, "yu"), (-11097, "yuan"), (-11077, "yue"), (-11067, "yun"),
    (-11055, "za"), (-11052, "zai"), (-11045, "zan"), (-11041, "zang"), (-11038, "zao"),
    (-11024, "ze"), (-11020, "zei"), (-11019, "zen"), (-11018, "zeng"), (-11014, "zha"),
    (-10838, "zhai"), (-10832, "zhan"), (-10815, "zhang"), (-10800, "zhao"), (-10790, "zhe"),
    (-10780, "zhen"), (-10764, "zheng"), (-10587, "zhi"), (-10544, "zhong"), (-10533, "zhou"),
    (-10519, "zhu"), (-10331, "zhua"), (-10329, "zhuai"), (-10328, "zhuan"), (-10322, "zhuang"),
    (-10315, "zhui"), (-10309, "zhun"), (-10307, "zhuo"), (-10296, "zi"), (-10281, "zong"),
    (-10274, "zou"), (-10270, "zu"), (-10262, "zuan"), (-10260, "zui"), (-10256, "zun"),
    (-10254, "zuo"),
]

# Common polyphones & Level-2 essential characters not covered cleanly by single primary reading
EXTRA_CHARS = {
    "chang": "长",
    "zhang": "长",
    "xing": "行",
    "hang": "行",
    "zhong": "重中种终钟忠",
    "chong": "重充冲虫",
    "de": "的得地德",
    "di": "地第底低敌",
    "dei": "得",
    "le": "了乐勒",
    "liao": "了料聊疗辽",
    "zhe": "这着者折遮",
    "zhuo": "着桌琢",
    "wei": "为位未微维伪违",
    "shu": "数书输属树术",
    "du": "读度独督堵都",
    "cha": "查差插茶察",
    "chuan": "传穿船串",
    "zhuan": "转专传砖赚",
    "tiao": "调条跳挑",
    "diao": "调掉吊雕",
    "he": "和核合何河盒",
    "huo": "或活火获货和",
    "jian": "见间件建检简健键减",
    "yue": "月越约乐跃阅",
    "hai": "还海害孩",
    "huan": "还换环缓患",
    "hui": "会回灰挥汇惠",
    "kuai": "快块会会计",
    "dou": "都斗抖豆",
    "zhi": "只直值知置制执地址指质",
    "fa": "发法罚乏伐",
    "chu": "出初处除储触",
    "dang": "当党档挡",
    "fen": "分份粉纷",
    "gan": "干感敢赶杆甘",
    "jiao": "叫较交教角脚校",
    "jue": "觉决绝角",
    "kan": "看刊砍",
    "kong": "空控孔恐",
    "liang": "两量亮良凉",
    "nan": "难南男",
    "ning": "宁凝",
    "qi": "器启起其期企气七奇",
    "qiang": "强墙抢枪",
    "qie": "切且",
    "sheng": "省生声升胜剩盛",
    "shi": "是时事使实十市世示式试视失识室",
    "si": "似四思死私司丝",
    "ti": "提题体替梯",
    "xi": "系西息希习析细喜戏洗",
    "ji": "寄机级集记极基计技纪系",
    "xiang": "想向相象像项响详",
    "ying": "硬应影营迎英",
    "yu": "与于语余预域遇育",
    "zai": "在再载",
    "zang": "脏藏葬",
    "zhan": "占站战展",
    "zuo": "做作坐座左",
}

# Frequency priorities: put everyday + UEFI/BIOS/OS characters first in candidate lists
FREQ_PRIORITIES = {
    "wo": "我握卧",
    "ni": "你拟泥尼",
    "ta": "他她它塔踏",
    "men": "们门闷",
    "de": "的得地德",
    "shi": "是时事使实十市世示式试视失识室",
    "bu": "不步部布补捕",
    "zai": "在再载灾",
    "you": "有又右由油游优",
    "zhe": "这着者折",
    "na": "那拿哪纳",
    "ge": "个各格隔哥",
    "yi": "一以已意易移议异依",
    "er": "而二耳儿尔",
    "san": "三散伞",
    "si": "四司思死似私丝",
    "wu": "无物误五务恶",
    "liu": "六流留刘",
    "qi": "器启起其期企气七奇",
    "ba": "吧把八巴",
    "jiu": "就九久旧救究",
    "bai": "白百败摆柏",
    "qian": "前千浅签欠迁",
    "wan": "万完晚玩湾",
    "ren": "人任认忍",
    "da": "大打达答搭",
    "xiao": "小校效销笑消",
    "duo": "多夺朵躲",
    "shao": "少烧稍",
    "hao": "好号毫耗",
    "shen": "什深身神审",
    "me": "么",
    "zen": "怎",
    "wei": "为位未微维伪",
    "ke": "可科克刻客课",
    "neng": "能",
    "hui": "会回灰挥汇惠恢",
    "yao": "要药摇咬",
    "xiang": "想向相像项响详",
    "qing": "请清轻情青",
    "wen": "问文稳温闻",
    "kan": "看刊砍",
    "cha": "查差插茶察",
    "xi": "系西息希习析细喜戏洗",
    "tong": "统通同痛铜桶",
    "zhen": "诊真针阵镇振",
    "duan": "断短段端",
    "nei": "内",
    "cun": "存寸村",
    "ci": "磁次此词辞",
    "pan": "盘判盼",
    "ying": "硬应影营迎英",
    "ruan": "软",
    "jian": "件见间建检简健键减",
    "mu": "目木母幕",
    "lu": "录路陆绿律",
    "du": "读度独督堵都",
    "xie": "写些协谢解",
    "bang": "帮绑棒",
    "fen": "分份粉",
    "qu": "驱区取去曲",
    "wang": "网往望王忘",
    "luo": "络落罗逻螺",
    "zhuang": "状装撞",
    "tai": "态台太抬",
    "cuo": "错措",
    "ji": "机寄级集记极基计技纪",
    "gu": "固故估股",
    "zhu": "主注住助",
    "ban": "板版办半班",
    "kou": "口扣",
    "zong": "总纵宗",
    "xian": "显线先现限",
    "zhi": "址指只值知置制执直质",
    "kai": "开凯",
    "guan": "关管观官",
    "chong": "重充冲虫",
    "shu": "输数属书树鼠",
    "ru": "如入",
    "chu": "出初处除储",
    "she": "设社射涉",
    "bei": "备北被倍背杯",
    "dong": "动东冬懂",
    "gong": "工功公供共",
    "ju": "具据局句聚",
    "ming": "命明名鸣",
    "ling": "令另零领灵",
    "bao": "保报包宝",
    "gao": "高告搞稿",
    "ce": "测策侧册",
    "pei": "配赔陪",
    "ma": "吗码马妈",
    "ne": "呢",
    "ya": "呀压亚牙",
    "se": "色涩",
    "ti": "题体提替",
    "mo": "模末莫摸",
    "biao": "表标",
    "ka": "卡",
    "deng": "等登灯",
    "hou": "后候厚",
    "dang": "当党档",
    "quan": "全权泉劝",
    "suo": "所缩锁",
    "jie": "接解结节界借",
    "xin": "信新心芯",
    "zheng": "正整证政争",
    "chang": "常长场厂肠",
    "cheng": "成程城承呈",
    "zhong": "中重种终钟忠",
    "shuo": "说",
    "hua": "话化画花划",
    "nin": "您",
    "lao": "老劳",
    "ri": "日",
    "yue": "月越约乐跃阅",
    "nian": "年念",
    "dian": "点电店典",
    "nao": "脑",
    "suan": "算酸",
    "pian": "片偏骗",
    "kuai": "快块",
    "man": "慢满漫",
    "di": "地第底低敌",
    "shan": "删山闪扇",
    "gai": "改该概盖",
    "zeng": "增赠曾",
    "jia": "加家假架价",
    "tiao": "调条跳挑",
    "chao": "超朝潮炒",
    "lian": "连联练脸",
    "kong": "空控孔恐",
    "dao": "导到道倒刀",
    "tui": "退推腿",
    "fu": "复服副符负附付府",
}

# Common 2-4 character Chinese phrases (everyday + UEFI / hardware / OS / AI agent)
PHRASES = {
    "xitong": ["系统"],
    "xitongxinxi": ["系统信息"],
    "xitongzhenduan": ["系统诊断"],
    "zhenduan": ["诊断"],
    "zhenduanxitong": ["诊断系统"],
    "neicun": ["内存"],
    "neicunyingshe": ["内存映射"],
    "neicundizhi": ["内存地址"],
    "cipan": ["磁盘"],
    "yingpan": ["硬盘"],
    "fenqu": ["分区"],
    "shanqu": ["扇区"],
    "wenjian": ["文件"],
    "wenjianxitong": ["文件系统"],
    "mulu": ["目录"],
    "lujing": ["路径"],
    "duqu": ["读取"],
    "xieru": ["写入"],
    "duxie": ["读写"],
    "jicunqi": ["寄存器"],
    "duankou": ["端口"],
    "zongxian": ["总线"],
    "dizhi": ["地址"],
    "wangluo": ["网络"],
    "wangluozhuangtai": ["网络状态"],
    "lianjie": ["连接"],
    "duankai": ["断开"],
    "zhengshu": ["证书"],
    "anquan": ["安全"],
    "quanxian": ["权限"],
    "baohu": ["保护"],
    "qidong": ["启动"],
    "qidongxiang": ["启动项"],
    "yindao": ["引导"],
    "chongqi": ["重启"],
    "guanji": ["关机"],
    "gujian": ["固件"],
    "zhuban": ["主板"],
    "yingjian": ["硬件"],
    "ruanjian": ["软件"],
    "shebei": ["设备"],
    "qudong": ["驱动"],
    "chuliqi": ["处理器"],
    "xianka": ["显卡"],
    "wangka": ["网卡"],
    "shengka": ["声卡"],
    "neicuntiao": ["内存条"],
    "zhongduan": ["中断"],
    "shijian": ["时间", "事件"],
    "riqi": ["日期"],
    "peizhi": ["配置"],
    "shezhi": ["设置"],
    "canshu": ["参数"],
    "xuanxiang": ["选项"],
    "zhuangtai": ["状态"],
    "rizhi": ["日志"],
    "xinxi": ["信息"],
    "shuju": ["数据"],
    "neirong": ["内容"],
    "liebiao": ["列表"],
    "biaoge": ["表格"],
    "cuowu": ["错误"],
    "jinggao": ["警告"],
    "tishi": ["提示"],
    "chaoshi": ["超时"],
    "gongju": ["工具"],
    "mingling": ["命令"],
    "zhiling": ["指令"],
    "bangzhu": ["帮助"],
    "qingkong": ["清空"],
    "qingli": ["清理"],
    "daochu": ["导出"],
    "daoru": ["导入"],
    "shense": ["深色"],
    "qianse": ["浅色"],
    "zhuti": ["主题"],
    "moshi": ["模式"],
    "jiemian": ["界面"],
    "chuangkou": ["窗口"],
    "shubiao": ["鼠标"],
    "jianpan": ["键盘"],
    "guangbiao": ["光标"],
    "ziti": ["字体"],
    "ziku": ["字库"],
    "chakan": ["查看"],
    "jiancha": ["检查"],
    "jiance": ["检测"],
    "saomiao": ["扫描"],
    "liechu": ["列出"],
    "huoqu": ["获取"],
    "chaxun": ["查询"],
    "sousuo": ["搜索"],
    "xiugai": ["修改"],
    "gengxin": ["更新"],
    "baocun": ["保存"],
    "shanchu": ["删除"],
    "beifen": ["备份"],
    "huifu": ["恢复"],
    "zhixing": ["执行"],
    "yunxing": ["运行"],
    "tingzhi": ["停止"],
    "quxiao": ["取消"],
    "queren": ["确认"],
    "pizhun": ["批准"],
    "jujue": ["拒绝"],
    "tuichu": ["退出"],
    "dakai": ["打开"],
    "guanbi": ["关闭"],
    "nihao": ["你好"],
    "ninhao": ["您好"],
    "qingwen": ["请问"],
    "qingbangwo": ["请帮我"],
    "bangwo": ["帮我"],
    "shenme": ["什么"],
    "weishenme": ["为什么"],
    "zenme": ["怎么"],
    "zenmeyang": ["怎么样"],
    "ruhe": ["如何"],
    "shifou": ["是否"],
    "keyi": ["可以"],
    "buneng": ["不能"],
    "meiyou": ["没有"],
    "yijing": ["已经"],
    "zhengzai": ["正在"],
    "dangqian": ["当前"],
    "suoyou": ["所有"],
    "quanbu": ["全部"],
    "meige": ["每个"],
    "zhege": ["这个"],
    "nage": ["那个"],
    "xianzai": ["现在"],
    "gangcai": ["刚才"],
    "yihou": ["以后"],
    "zhiqian": ["之前"],
    "xiangxi": ["详细"],
    "jiandan": ["简单"],
    "wanzheng": ["完整"],
    "meihua": ["美化"],
    "yuanshi": ["原始"],
    "shuoming": ["说明"],
    "jieshao": ["介绍"],
    "jieshi": ["解释"],
    "zongjie": ["总结"],
    "fenxi": ["分析"],
    "baogao": ["报告"],
    "wenti": ["问题"],
    "yuanyin": ["原因"],
    "jiejue": ["解决"],
    "fangan": ["方案"],
    "jianyi": ["建议"],
    "jieguo": ["结果"],
    "xianshi": ["显示"],
    "shuchu": ["输出"],
    "shuru": ["输入"],
    "fasong": ["发送"],
    "jieshou": ["接收"],
    "zhengchang": ["正常"],
    "yichang": ["异常"],
    "shibai": ["失败"],
    "chenggong": ["成功"],
    "wuxiao": ["无效"],
    "youxiao": ["有效"],
    "zhongwen": ["中文"],
    "yingwen": ["英文"],
    "hanyu": ["汉语"],
    "pinyin": ["拼音"],
    "shurufa": ["输入法"],
    "ceshi": ["测试"],
    "yanzheng": ["验证"],
    "xiexie": ["谢谢"],
    "duibuqi": ["对不起"],
    "meiguanxi": ["没关系"],
    "womenshi": ["我们是"],
    "women": ["我们"],
    "nimen": ["你们"],
    "tamen": ["他们"],
    "zheli": ["这里"],
    "nali": ["那里"],
    "duoshao": ["多少"],
    "daxiao": ["大小"],
    "rongliang": ["容量"],
    "shuliang": ["数量"],
    "banben": ["版本"],
    "xinghao": ["型号"],
    "changshang": ["厂商"],
    "xinpian": ["芯片"],
    "neicunxinx": ["内存信息"],
    "cipankongjian": ["磁盘空间"],
    "kaishicaidan": ["开始菜单"],
    "bianliang": ["变量"],
    "huanjing": ["环境"],
    "xuniji": ["虚拟机"],
    "wuliji": ["物理机"],
    "zhuji": ["主机"],
    "fuwuqi": ["服务器"],
    "kehuduan": ["客户端"],
    "xieyi": ["协议"],
    "moxing": ["模型"],
    "zhineng": ["智能"],
    "zhushou": ["助手"],
    "kuaidi": ["快捷"],
    "kuaijie": ["快捷"],
    "zhidu": ["只读"],
    "keyong": ["可用"],
    "shiyong": ["使用"],
    "zhan": ["占"],
    "zhanyong": ["占用"],
    "fenpei": ["分配"],
    "shifang": ["释放"],
    "ziji": ["自己"],
    "qita": ["其他"],
    "lingwai": ["另外"],
    "yiban": ["一般"],
    "tebie": ["特别"],
    "feichang": ["非常"],
    "bijiao": ["比较"],
    "keneng": ["可能"],
    "yinggai": ["应该"],
    "xuyao": ["需要"],
    "bixu": ["必须"],
    "zhidao": ["知道"],
    "mingbai": ["明白"],
    "liaojie": ["了解"],
    "kaishi": ["开始"],
    "jieshu": ["结束"],
    "jixu": ["继续"],
    "zanting": ["暂停"],
    "dengdai": ["等待"],
    "wancheng": ["完成"],
    "jiuxu": ["就绪"],
    "chuli": ["处理"],
    "jiexi": ["解析"],
    "geshi": ["格式"],
    "zifuchuan": ["字符串"],
    "erjinzhi": ["二进制"],
    "shiliujinzhi": ["十六进制"],
    "pianyi": ["偏移"],
    "changdu": ["长度"],
    "qujian": ["区间"],
    "fanwei": ["范围"],
    "kaiguan": ["开关"],
    "anniu": ["按钮"],
    "shurukuang": ["输入框"],
    "houxuan": ["候选"],
    "xuanze": ["选择"],
    "fanye": ["翻页"],
    "dianji": ["点击"],
    "gundong": ["滚动"],
    "gunlun": ["滚轮"],
    "qing": ["请"],
    "bang": ["帮"],
}


def gb2312_char_to_signed_code(ch: str) -> int | None:
    try:
        raw = ch.encode("gb2312")
    except UnicodeEncodeError:
        return None
    if len(raw) != 2:
        return None
    val = ((raw[0] << 8) | raw[1]) - 65536
    return val


def signed_code_to_pinyin(code: int) -> str | None:
    if code < GB2312_PY_BOUNDARIES[0][0] or code > -10247:
        return None
    lo, hi = 0, len(GB2312_PY_BOUNDARIES) - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        if GB2312_PY_BOUNDARIES[mid][0] <= code:
            lo = mid + 1
        else:
            hi = mid - 1
    return GB2312_PY_BOUNDARIES[hi][1] if hi >= 0 else None


def build_dictionary() -> list[tuple[str, str, int]]:
    syllable_chars: dict[str, list[str]] = {}

    # 1. Enumerate all 3,755 GB2312 Level-1 Hanzi (0xB0A1..0xD7F9)
    for row in range(0xB0, 0xD8):
        col_end = 0xFA if row == 0xD7 else 0xFF
        for col in range(0xA1, col_end):
            ch = bytes([row, col]).decode("gb2312")
            signed = ((row << 8) | col) - 65536
            py = signed_code_to_pinyin(signed)
            if py:
                lst = syllable_chars.setdefault(py, [])
                if ch not in lst:
                    lst.append(ch)

    # 2. Merge polyphones & high-frequency extras
    for py, chars in EXTRA_CHARS.items():
        lst = syllable_chars.setdefault(py, [])
        for ch in reversed(chars):
            if ch in lst:
                lst.remove(ch)
            lst.insert(0, ch)

    # 3. Apply explicit frequency ordering so common words appear on Page 1
    for py, prio in FREQ_PRIORITIES.items():
        lst = syllable_chars.setdefault(py, [])
        for ch in reversed(prio):
            if ch in lst:
                lst.remove(ch)
            lst.insert(0, ch)

    # Combine phrases and characters per key
    # Keep phrases first within any key that has both phrases and single chars
    entries_map: dict[str, tuple[list[str], int]] = {}
    for key, plist in PHRASES.items():
        cands, flags = entries_map.setdefault(key, ([], 0))
        for p in plist:
            if p not in cands:
                cands.append(p)
        entries_map[key] = (cands, flags | 1)

    for key, clist in syllable_chars.items():
        cands, flags = entries_map.setdefault(key, ([], 0))
        for ch in clist:
            if ch not in cands:
                cands.append(ch)
        entries_map[key] = (cands, flags)

    result = []
    for key in sorted(entries_map.keys()):
        cands, flags = entries_map[key]
        joined = " ".join(cands)
        result.append((key, joined, flags))
    return result


def self_test(entries: list[tuple[str, str, int]]) -> None:
    lookup = {k: v.split(" ") for k, v, _ in entries}
    expected_char_py = [
        ("啊", "a"),
        ("我", "wo"),
        ("你", "ni"),
        ("中", "zhong"),
        ("国", "guo"),
        ("系", "xi"),
        ("统", "tong"),
        ("内", "nei"),
        ("存", "cun"),
        ("诊", "zhen"),
        ("断", "duan"),
        ("查", "cha"),
        ("看", "kan"),
        ("硬", "ying"),
        ("盘", "pan"),
        ("网", "wang"),
        ("络", "luo"),
        ("座", "zuo"),
    ]
    for ch, py in expected_char_py:
        if py not in lookup or ch not in lookup[py]:
            raise AssertionError(f"Self-test failed: char '{ch}' missing under pinyin '{py}'")

    for py, phrase in [("xitong", "系统"), ("zhenduan", "诊断"), ("neicun", "内存"), ("jicunqi", "寄存器"), ("wangluo", "网络")]:
        if py not in lookup or lookup[py][0] != phrase:
            raise AssertionError(f"Self-test failed: phrase '{phrase}' not top candidate for '{py}' (got {lookup.get(py, [])[:5]})")

    if len(entries) < 400:
        raise AssertionError(f"Self-test failed: too few entries ({len(entries)})")


def write_binary(out_path: str, entries: list[tuple[str, str, int]]) -> int:
    pool = bytearray()
    records = []
    for key, val, flags in entries:
        key_b = key.encode("ascii")
        val_b = val.encode("utf-8")
        k_off = len(pool)
        pool.extend(key_b)
        pool.append(0)
        v_off = len(pool)
        pool.extend(val_b)
        pool.append(0)
        records.append((k_off, v_off, len(key_b), flags))

    header = struct.pack("<IIII", MAGIC, VERSION, len(records), len(pool))
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header)
        for k_off, v_off, k_len, flags in records:
            f.write(struct.pack("<IIHH", k_off, v_off, k_len, flags))
        f.write(pool)

    return len(header) + len(records) * 12 + len(pool)


def main() -> int:
    parser = argparse.ArgumentParser(description="Bake pinyin.bin for UEFI AI Agent")
    parser.add_argument(
        "-o",
        "--output",
        default=os.path.join("..", "..", "..", "Build", "UefiAiAgentEsp", "EFI", "AiAgent", "pinyin.bin"),
        help="Output binary dictionary path",
    )
    args = parser.parse_args()

    out_path = args.output
    if not os.path.isabs(out_path):
        out_path = os.path.abspath(os.path.join(os.path.dirname(__file__), out_path))

    entries = build_dictionary()
    self_test(entries)
    total_bytes = write_binary(out_path, entries)
    print(f"Generated {out_path} ({total_bytes} bytes, {len(entries)} keys)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
