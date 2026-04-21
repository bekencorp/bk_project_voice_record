all-app.bin是我编译的bin可以对比测试
电子表格是在开发板上测的电流
lc3decoder目录是PC端lc3格式解码工具; 调用形式：  ./lc3dec.exe  in.lc3  out.wav
///////////////////////////////
编译命令make bk7258 PROJECR=audio_ns_recoder

///////////////////////////////
烧录后发送命令(需要插入SD卡)开始录音


///////////////////////////////
命令格式: (前3个参数顺序不能错)
开始录音:
aud_ns_recoder  start  文件名  [单/双mic]  [保存数据模式]  [vad]
结束录音:
aud_ns_recoder  stop

注意：
1)双mic情况对两个mic距离；一致性；使用角度有要求；当前配置情况最好是两个mic距离2cm左右；采集的语音是两个mic连线0度方向入射
2)开启vad的情况下sd卡不保存静音数据, 只保存有语音的数据；vad性能和不同mic灵敏度有一定关系
3)lc3格式解码可以配合附件里面的lc3dec.exe;    调用形式：  ./lc3dec.exe  in.lc3  out.wav


命令示例：
注意：前3个参数不能省略且顺序不能错；后3个参数可省略; 
省略的情况下默认 单声道(mono); 保存原始数据和降噪数据(all); 语音活动检测关闭(vadn)
声道可选dual表示双麦克降噪； 保存数据可选enc表示只保存降噪数据； ori表示只保存麦克风原始数据； 语音活动检测可选vady,表示只保存有语音的数据，静音段不保存

//保持wav格式; 单mic; 保存原始麦克风数据和降噪数据; 
aud_ns_recoder start aa.wav mono all

//保持wav格式; 单mic; 保存降噪数据
aud_ns_recoder start bb.wav mono enc vadn

//保持wav格式; 单mic; 保存语音段麦克风数据和降噪数据
aud_ns_recoder start cc.wav mono all vady

//保持lc3格式; 单mic; 保存原始麦克风数据
aud_ns_recoder start dd.lc3 mono ori

//保持lc3格式; 单mic; 保存语音段原始麦克风数据和降噪数据
aud_ns_recoder start ee.lc3 mono all  vady

//保持lc3格式; 双mic; 保存原始麦克风数据和降噪数据
aud_ns_recoder start ff.lc3 dual all