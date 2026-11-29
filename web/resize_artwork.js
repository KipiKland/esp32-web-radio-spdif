async function resizeArtwork(file, outputType=file.type){
  if(file.type!=="image/jpeg"&&file.type!=="image/png")return file;
  const url=URL.createObjectURL(file);
  try{
    const image=new Image();
    image.src=url;
    await image.decode();
    const scale=192/Math.max(image.naturalWidth,image.naturalHeight);
    if(scale>=1&&outputType===file.type&&file.size<=256*1024)return file;
    const canvas=document.createElement("canvas");
    canvas.width=Math.max(1,Math.round(image.naturalWidth*Math.min(1,scale)));
    canvas.height=Math.max(1,Math.round(image.naturalHeight*Math.min(1,scale)));
    const context=canvas.getContext("2d");
    context.imageSmoothingQuality="high";
    context.drawImage(image,0,0,canvas.width,canvas.height);
    const resized=await new Promise(resolve=>canvas.toBlob(resolve,outputType,.85));
    return resized&&resized.type===outputType&&resized.size<file.size?resized:file;
  }catch{
    return file;
  }finally{
    URL.revokeObjectURL(url);
  }
}
